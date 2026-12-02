#include "flash_probe.hpp"

#include <array>

namespace freescope::storage {
namespace {

constexpr std::uint64_t kMinSupportedCapacity = 32ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kMaxSupportedCapacity = 256ULL * 1024ULL * 1024ULL;

struct KnownPart {
    std::uint8_t manufacturer;
    std::uint8_t memoryType;
    std::uint8_t capacityCode;
    std::uint64_t capacityBytes;
    bool supports4ByteOpcodes;
    bool dualDie;
    bool verifiedHardware;
    const char* name;
};

/* Explicit JEDEC lookup table: note Winbond/Micron/Infineon 512 Mbit parts encode capacity as 0x20, NOT 0x1A. */
constexpr std::array<KnownPart, 6> kKnownParts{{
    {0xEFU, 0x40U, 0x19U, 32ULL * 1024ULL * 1024ULL, true, false, true,  "W25Q256JV"},
    {0xEFU, 0x70U, 0x19U, 32ULL * 1024ULL * 1024ULL, true, false, true,  "W25Q256JV-DTR"},
    {0xEFU, 0x40U, 0x20U, 64ULL * 1024ULL * 1024ULL, true, false, false, "W25Q512JV (TBD)"},
    {0xEFU, 0x70U, 0x20U, 64ULL * 1024ULL * 1024ULL, true, false, false, "W25Q512JV-DTR (TBD)"},
    {0x20U, 0xBAU, 0x20U, 64ULL * 1024ULL * 1024ULL, true, false, false, "MT25QL512ABB (TBD)"},
    {0x01U, 0x02U, 0x20U, 64ULL * 1024ULL * 1024ULL, true, false, false, "S25FL512S (TBD)"},
}};

inline std::uint32_t readLe32(const std::uint8_t* p)
{
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) |
           (static_cast<std::uint32_t>(p[3]) << 24U);
}

bool decodeBfptDwords(std::uint32_t dword1, std::uint32_t dword2,
                      std::uint64_t& outCapacityBytes, bool& outSupports4Byte)
{
    const std::uint32_t addrBytes = (dword1 >> 17U) & 0x3U;
    outSupports4Byte = (addrBytes == 1U || addrBytes == 2U);
    if((dword2 & 0x80000000U) == 0U) {
        const std::uint64_t bits = static_cast<std::uint64_t>(dword2) + 1ULL;
        if((bits & 7ULL) != 0ULL) {
            return false;
        }
        outCapacityBytes = bits >> 3U;
    } else {
        const std::uint32_t exp = dword2 & 0x7FFFFFFFU;
        if(exp < 3U || exp >= 63U) {
            return false;
        }
        outCapacityBytes = 1ULL << (exp - 3U);
    }
    return outCapacityBytes >= 4096ULL;
}

} // namespace

bool parseSfdpCapacity(const std::uint8_t* sfdp, std::size_t len,
                       std::uint64_t& outCapacityBytes, bool& outSupports4Byte)
{
    outCapacityBytes = 0;
    outSupports4Byte = false;
    if(sfdp == nullptr || len < 16U) {
        return false;
    }
    if(sfdp[0] != 0x53U || sfdp[1] != 0x46U || sfdp[2] != 0x44U || sfdp[3] != 0x50U) {
        return false;
    }
    const std::uint8_t majorRev = sfdp[5];
    const std::size_t nph = static_cast<std::size_t>(sfdp[6]) + 1U;
    const std::size_t headersEnd = 8U + nph * 8U;
    if(majorRev < 1U || headersEnd > len) {
        return false;
    }

    for(std::size_t i = 0; i < nph; ++i) {
        const std::size_t hdrOff = 8U + i * 8U;
        const std::uint8_t idLsb = sfdp[hdrOff + 0U];
        const std::uint8_t idMsb = sfdp[hdrOff + 7U];
        const std::size_t dwordCount = static_cast<std::size_t>(sfdp[hdrOff + 3U]);
        const std::size_t tablePtr =
            static_cast<std::size_t>(sfdp[hdrOff + 4U]) |
            (static_cast<std::size_t>(sfdp[hdrOff + 5U]) << 8U) |
            (static_cast<std::size_t>(sfdp[hdrOff + 6U]) << 16U);

        if(idLsb == 0x00U && idMsb == 0xFFU) {
            const std::size_t tableBytes = dwordCount * 4U;
            if(dwordCount < 2U || tablePtr < headersEnd || tablePtr > len || tableBytes > len - tablePtr) {
                return false;
            }
            const std::uint32_t dword1 = readLe32(sfdp + tablePtr + 0U);
            const std::uint32_t dword2 = readLe32(sfdp + tablePtr + 4U);
            return decodeBfptDwords(dword1, dword2, outCapacityBytes, outSupports4Byte);
        }
    }
    return false;
}

bool lookupJedecTable(const JedecId& id, FlashDeviceInfo& outInfo)
{
    for(const auto& part : kKnownParts) {
        if(part.manufacturer == id.manufacturer &&
           part.memoryType == id.memoryType &&
           part.capacityCode == id.capacityCode) {
            outInfo = {};
            outInfo.jedec = id;
            outInfo.capacityBytes = part.capacityBytes;
            outInfo.supports4ByteOpcodes = part.supports4ByteOpcodes;
            outInfo.dualDie = part.dualDie;
            outInfo.verifiedHardware = part.verifiedHardware;
            outInfo.partName = part.name;
            return true;
        }
    }
    return false;
}

FlashProbeStatus probeFlash(const FlashHal& hal, FlashDeviceInfo& outInfo)
{
    outInfo = {};
    JedecId jedec{};
    if(hal.readJedecId(jedec) != FlashStatus::Ok) {
        return FlashProbeStatus::HalError;
    }

    /* Enforce F1 §2.4: part MUST exist in verified JEDEC table (never admit unknown part via SFDP alone,
       because dedicated 4-byte opcode support and dual-die details require datasheet verification). */
    FlashDeviceInfo jedecInfo{};
    const bool inTable = lookupJedecTable(jedec, jedecInfo);

    /* Dynamically read SFDP header + parameter headers + BFPT at arbitrary pointer offset. */
    std::array<std::uint8_t, 8> hdr{};
    bool sfdpPresent = false;
    bool sfdpOk = false;
    std::uint64_t sfdpCap = 0;
    bool sfdp4B = false;
    if(hal.readSfdp(0U, hdr.data(), hdr.size()) == FlashStatus::Ok &&
       hdr[0] == 0x53U && hdr[1] == 0x46U && hdr[2] == 0x44U && hdr[3] == 0x50U && hdr[5] >= 1U) {
        sfdpPresent = true;
        const std::size_t nph = static_cast<std::size_t>(hdr[6]) + 1U;
        const std::size_t headersEnd = 8U + nph * 8U;
        for(std::size_t i = 0; i < nph; ++i) {
            std::array<std::uint8_t, 8> ph{};
            if(hal.readSfdp(static_cast<std::uint32_t>(8U + i * 8U), ph.data(), ph.size()) != FlashStatus::Ok) {
                break;
            }
            if(ph[0] == 0x00U && ph[7] == 0xFFU) {
                const std::size_t dwords = static_cast<std::size_t>(ph[3]);
                const std::uint32_t ptr =
                    static_cast<std::uint32_t>(ph[4]) |
                    (static_cast<std::uint32_t>(ph[5]) << 8U) |
                    (static_cast<std::uint32_t>(ph[6]) << 16U);
                if(dwords >= 2U && ptr >= headersEnd) {
                    std::array<std::uint8_t, 8> bfpt{};
                    if(hal.readSfdp(ptr, bfpt.data(), bfpt.size()) == FlashStatus::Ok) {
                        sfdpOk = decodeBfptDwords(readLe32(bfpt.data()), readLe32(bfpt.data() + 4U),
                                                  sfdpCap, sfdp4B);
                    }
                }
                break;
            }
        }
    }

    if(!inTable) {
        if(sfdpOk && sfdpCap < kMinSupportedCapacity) {
            return FlashProbeStatus::CapacityTooSmall;
        }
        return FlashProbeStatus::UnsupportedDevice;
    }

    if(sfdpPresent && !sfdpOk) {
        return FlashProbeStatus::InvalidSfdp;
    }
    if(sfdpOk && sfdpCap != jedecInfo.capacityBytes) {
        return FlashProbeStatus::CapacityMismatch;
    }

    outInfo = jedecInfo;
    outInfo.sfdpValid = sfdpOk;
    if(outInfo.capacityBytes < kMinSupportedCapacity) {
        return FlashProbeStatus::CapacityTooSmall;
    }
    if(outInfo.capacityBytes > kMaxSupportedCapacity || !outInfo.supports4ByteOpcodes) {
        return FlashProbeStatus::UnsupportedDevice;
    }
    return FlashProbeStatus::Ok;
}

} // namespace freescope::storage
