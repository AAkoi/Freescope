#include "flash_layout.hpp"
#include "crc32.hpp"

namespace freescope::storage {
namespace {

constexpr std::uint32_t kMiB = 1024U * 1024U;
constexpr std::uint32_t kFixedRegionEnd = 20U * kMiB; /* 0x1400000: 16M boot/factory + 2M SYSFS + 2M FONTS */
constexpr std::uint64_t kMaxFlashSizeBytes = 256ULL * kMiB;

inline void writeLe32(std::uint8_t* dst, std::uint32_t v)
{
    dst[0] = static_cast<std::uint8_t>(v & 0xFFU);
    dst[1] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    dst[2] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
    dst[3] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
}

inline void writeLe64(std::uint8_t* dst, std::uint64_t v)
{
    writeLe32(dst, static_cast<std::uint32_t>(v & 0xFFFFFFFFULL));
    writeLe32(dst + 4U, static_cast<std::uint32_t>(v >> 32U));
}

inline std::uint32_t readLe32(const std::uint8_t* src)
{
    return static_cast<std::uint32_t>(src[0]) |
           (static_cast<std::uint32_t>(src[1]) << 8U) |
           (static_cast<std::uint32_t>(src[2]) << 16U) |
           (static_cast<std::uint32_t>(src[3]) << 24U);
}

inline std::uint64_t readLe64(const std::uint8_t* src)
{
    return static_cast<std::uint64_t>(readLe32(src)) |
           (static_cast<std::uint64_t>(readLe32(src + 4U)) << 32U);
}

std::uint32_t computeLayoutCrc(const FlashLayout& layout)
{
    std::uint8_t buf[12U + static_cast<std::size_t>(PartitionId::Count) * 16U]{};
    writeLe32(buf + 0U, layout.layoutVersion);
    writeLe64(buf + 4U, layout.flashSizeBytes);
    std::size_t pos = 12U;
    for(const auto& p : layout.partitions) {
        buf[pos + 0U] = static_cast<std::uint8_t>(p.id);
        buf[pos + 1U] = p.readOnlyRuntime ? 1U : 0U;
        buf[pos + 2U] = p.bootCritical ? 1U : 0U;
        buf[pos + 3U] = 0U;
        writeLe32(buf + pos + 4U, p.offset);
        writeLe32(buf + pos + 8U, p.size);
        writeLe32(buf + pos + 12U, p.eraseBlockSize);
        pos += 16U;
    }
    return crc32Compute(buf, pos);
}

void populateCanonical(std::uint64_t flashSizeBytes, FlashLayout& outLayout)
{
    const std::uint32_t mediaSize = static_cast<std::uint32_t>(flashSizeBytes - kFixedRegionEnd);
    outLayout.layoutVersion = kLayoutVersion;
    outLayout.flashSizeBytes = flashSizeBytes;
    outLayout.partitions = {{
        {PartitionId::Boot0,   0x0000000U, 512U * 1024U,           kFlashBlock64k, true,  true,  "BOOT0"},
        {PartitionId::BootCtl, 0x0080000U, 512U * 1024U,           kFlashBlock64k, false, true,  "BOOTCTL"},
        {PartitionId::SlotA,   0x0100000U, 7U * kMiB + 256U*1024U, kFlashBlock64k, false, true,  "SLOT_A"},
        {PartitionId::SlotB,   0x0840000U, 7U * kMiB + 256U*1024U, kFlashBlock64k, false, true,  "SLOT_B"},
        {PartitionId::Factory, 0x0F80000U, 512U * 1024U,           kFlashBlock64k, true,  true,  "FACTORY"},
        {PartitionId::SysFs,   0x1000000U, 2U * kMiB,              kFlashSector4k, false, false, "SYSFS"},
        {PartitionId::Fonts,   0x1200000U, 2U * kMiB,              kFlashBlock64k, true,  false, "FONTS"},
        {PartitionId::MediaFs, 0x1400000U, mediaSize,              kFlashBlock64k, false, false, "MEDIAFS"},
    }};
    outLayout.crc32 = computeLayoutCrc(outLayout);
}

} // namespace

bool deriveFlashLayout(std::uint64_t flashSizeBytes, FlashLayout& outLayout)
{
    outLayout = {};
    if(flashSizeBytes < kMinFlashSizeBytes ||
       flashSizeBytes > kMaxFlashSizeBytes ||
       (flashSizeBytes % kFlashBlock64k) != 0ULL) {
        return false;
    }
    populateCanonical(flashSizeBytes, outLayout);
    return validateFlashLayout(outLayout);
}

bool validateFlashLayout(const FlashLayout& layout)
{
    if(layout.layoutVersion != kLayoutVersion ||
       layout.flashSizeBytes < kMinFlashSizeBytes ||
       layout.flashSizeBytes > kMaxFlashSizeBytes ||
       (layout.flashSizeBytes % kFlashBlock64k) != 0ULL) {
        return false;
    }
    /* Enforce exact canonical geometry & immutable bootCritical/readOnlyRuntime flags (prevents flag spoofing). */
    FlashLayout canonical{};
    populateCanonical(layout.flashSizeBytes, canonical);
    std::uint64_t expectedOffset = 0ULL;
    for(std::size_t i = 0; i < layout.partitions.size(); ++i) {
        const auto& p = layout.partitions[i];
        const auto& c = canonical.partitions[i];
        if(p.id != c.id || p.offset != c.offset || p.size != c.size ||
           p.eraseBlockSize != c.eraseBlockSize ||
           p.readOnlyRuntime != c.readOnlyRuntime ||
           p.bootCritical != c.bootCritical) {
            return false;
        }
        if((p.offset % kFlashBlock64k) != 0U || (p.size % kFlashBlock64k) != 0U) {
            return false;
        }
        if(static_cast<std::uint64_t>(p.offset) != expectedOffset) {
            return false;
        }
        const std::uint64_t end = static_cast<std::uint64_t>(p.offset) + static_cast<std::uint64_t>(p.size);
        if(p.bootCritical && (end > kBootRomLimitBytes || (p.offset % kMultiBootAlignBytes) != 0U)) {
            return false;
        }
        expectedOffset = end;
    }
    if(expectedOffset != layout.flashSizeBytes) {
        return false;
    }
    return layout.crc32 == canonical.crc32 && layout.crc32 == computeLayoutCrc(layout);
}

bool encodeBootCtl(const BootCtlRecord& rec, std::uint8_t out[kBootCtlWireBytes])
{
    if(out == nullptr || rec.magic != kBootCtlMagic || rec.activeSlot > 1U ||
       rec.confirmed > 1U || rec.maxAttempts == 0U) {
        return false;
    }
    writeLe32(out + 0U, rec.magic);
    writeLe32(out + 4U, rec.seq);
    writeLe32(out + 8U, rec.layoutVersion);
    writeLe64(out + 12U, rec.flashSizeBytes);
    writeLe32(out + 20U, rec.layoutCrc32);
    out[24U] = rec.activeSlot;
    out[25U] = rec.confirmed;
    out[26U] = rec.bootAttempts;
    out[27U] = rec.maxAttempts;
    writeLe32(out + 28U, rec.slotACrc32);
    writeLe32(out + 32U, rec.slotBCrc32);
    writeLe32(out + 36U, rec.slotAVersion);
    writeLe32(out + 40U, rec.slotBVersion);
    const std::uint32_t crc = crc32Compute(out, 44U);
    writeLe32(out + 44U, crc);
    writeLe32(out + 48U, ~crc);
    return true;
}

bool decodeBootCtl(const std::uint8_t in[kBootCtlWireBytes], BootCtlRecord& out)
{
    out = {};
    if(in == nullptr) {
        return false;
    }
    const std::uint32_t storedCrc = readLe32(in + 44U);
    const std::uint32_t invCrc = readLe32(in + 48U);
    if((storedCrc ^ invCrc) != 0xFFFFFFFFU) {
        return false;
    }
    if(crc32Compute(in, 44U) != storedCrc) {
        return false;
    }
    const std::uint32_t magic = readLe32(in + 0U);
    if(magic != kBootCtlMagic) {
        return false;
    }
    const std::uint8_t activeSlot = in[24U];
    const std::uint8_t confirmed = in[25U];
    const std::uint8_t maxAttempts = in[27U];
    if(activeSlot > 1U || confirmed > 1U || maxAttempts == 0U) {
        return false;
    }
    out.magic = magic;
    out.seq = readLe32(in + 4U);
    out.layoutVersion = readLe32(in + 8U);
    out.flashSizeBytes = readLe64(in + 12U);
    out.layoutCrc32 = readLe32(in + 20U);
    out.activeSlot = activeSlot;
    out.confirmed = confirmed;
    out.bootAttempts = in[26U];
    out.maxAttempts = maxAttempts;
    out.slotACrc32 = readLe32(in + 28U);
    out.slotBCrc32 = readLe32(in + 32U);
    out.slotAVersion = readLe32(in + 36U);
    out.slotBVersion = readLe32(in + 40U);
    out.recordCrc32 = storedCrc;
    return true;
}

bool selectActiveBootCtl(const std::uint8_t* sec0, std::size_t len0,
                         const std::uint8_t* sec1, std::size_t len1,
                         BootCtlRecord& outActive, std::uint8_t& outSectorIndex)
{
    BootCtlRecord r0{}, r1{};
    const bool ok0 = (sec0 != nullptr && len0 >= kBootCtlWireBytes) && decodeBootCtl(sec0, r0);
    const bool ok1 = (sec1 != nullptr && len1 >= kBootCtlWireBytes) && decodeBootCtl(sec1, r1);
    if(!ok0 && !ok1) {
        return false;
    }
    if(ok0 && !ok1) {
        outActive = r0;
        outSectorIndex = 0U;
        return true;
    }
    if(!ok0 && ok1) {
        outActive = r1;
        outSectorIndex = 1U;
        return true;
    }
    const std::int32_t diff = static_cast<std::int32_t>(r1.seq - r0.seq);
    if(diff > 0) {
        outActive = r1;
        outSectorIndex = 1U;
    } else {
        outActive = r0;
        outSectorIndex = 0U;
    }
    return true;
}

BootSlot stepBootSelection(BootCtlRecord& rec, bool& outRolledBack)
{
    outRolledBack = false;
    if(rec.confirmed != 0U) {
        return rec.activeSlot == 0U ? BootSlot::SlotA : BootSlot::SlotB;
    }
    if(rec.bootAttempts >= rec.maxAttempts) {
        rec.activeSlot = (rec.activeSlot == 0U) ? 1U : 0U;
        rec.confirmed = 1U;
        rec.bootAttempts = 0U;
        ++rec.seq;
        outRolledBack = true;
        return rec.activeSlot == 0U ? BootSlot::SlotA : BootSlot::SlotB;
    }
    ++rec.bootAttempts;
    ++rec.seq;
    return rec.activeSlot == 0U ? BootSlot::SlotA : BootSlot::SlotB;
}

BootCtlStatus BootCtlStore::loadActive(const FlashHal& hal, const FlashLayout& probedLayout,
                                       BootCtlRecord& outActive, std::uint8_t& outSectorIndex)
{
    outActive = {};
    outSectorIndex = 0U;
    if(!validateFlashLayout(probedLayout)) {
        return BootCtlStatus::InvalidArg;
    }
    const auto& bc = probedLayout.get(PartitionId::BootCtl);
    if(bc.size < 2U * kFlashBlock64k) {
        return BootCtlStatus::InvalidArg;
    }
    std::uint8_t s0[kBootCtlWireBytes]{};
    std::uint8_t s1[kBootCtlWireBytes]{};
    if(hal.read(bc.offset, s0, sizeof(s0)) != FlashStatus::Ok ||
       hal.read(bc.offset + kFlashBlock64k, s1, sizeof(s1)) != FlashStatus::Ok) {
        return BootCtlStatus::IoError;
    }
    if(!selectActiveBootCtl(s0, sizeof(s0), s1, sizeof(s1), outActive, outSectorIndex)) {
        return BootCtlStatus::NotFound;
    }
    /* Enforce F1 §2.5: mismatch with probed capacity or layout CRC enters read-only + alarm (no auto-rewrite). */
    if(outActive.layoutVersion != probedLayout.layoutVersion ||
       outActive.flashSizeBytes != probedLayout.flashSizeBytes ||
       outActive.layoutCrc32 != probedLayout.crc32) {
        return BootCtlStatus::LayoutMismatchReadOnly;
    }
    return BootCtlStatus::Ok;
}

BootCtlStatus BootCtlStore::commitNext(FlashHal& hal, const FlashLayout& layout,
                                       const BootCtlRecord& nextRec, std::uint8_t currentSectorIndex,
                                       std::uint8_t& outNewSectorIndex)
{
    if(!validateFlashLayout(layout) || currentSectorIndex > 1U ||
       nextRec.layoutVersion != layout.layoutVersion ||
       nextRec.flashSizeBytes != layout.flashSizeBytes ||
       nextRec.layoutCrc32 != layout.crc32) {
        return BootCtlStatus::InvalidArg;
    }
    std::uint8_t wire[kBootCtlWireBytes]{};
    if(!encodeBootCtl(nextRec, wire)) {
        return BootCtlStatus::InvalidArg;
    }
    const std::uint8_t targetSec = (currentSectorIndex == 0U) ? 1U : 0U;
    const std::uint32_t addr = layout.get(PartitionId::BootCtl).offset +
                               static_cast<std::uint32_t>(targetSec) * kFlashBlock64k;
    if(hal.erase64k(addr) != FlashStatus::Ok) {
        return BootCtlStatus::IoError;
    }
    if(hal.program(addr, wire, sizeof(wire)) != FlashStatus::Ok) {
        return BootCtlStatus::IoError;
    }
    if(hal.sync() != FlashStatus::Ok) {
        return BootCtlStatus::IoError;
    }
    outNewSectorIndex = targetSec;
    return BootCtlStatus::Ok;
}

} // namespace freescope::storage
