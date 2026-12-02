#include "flash_hal_sim.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace freescope::storage::sim {

FlashHalSim::FlashHalSim(std::uint64_t sizeBytes, JedecId jedec, std::string backingFile)
    : jedec_(jedec), backingFile_(std::move(backingFile)), data_(static_cast<std::size_t>(sizeBytes), 0xFFU)
{
    configureDefaultSfdp();
    if(!backingFile_.empty()) {
        std::ifstream in(backingFile_, std::ios::binary);
        if(in.good()) {
            in.read(reinterpret_cast<char*>(data_.data()), static_cast<std::streamsize>(data_.size()));
        }
    }
}

void FlashHalSim::configureDefaultSfdp()
{
    /* Authentic JESD216B SFDP layout (Winbond W25Q256JV / W25Q512JV datasheet format):
       - Header (8B): "SFDP", rev 1.6, NPH=0 (1 parameter header), access=0xFF
       - BFPT Parameter Header (8B): ID=0x00, rev 1.6, length=16 DWORDs, pointer=0x000080, ID_MSB=0xFF
       - BFPT @ 0x80:
         DWORD1: 4KB erase=0x20, addr bytes=01 (3B/4B), fast read support
         DWORD2: density in bits - 1 = (sizeBytes * 8) - 1 */
    sfdp_.assign(256U, 0xFFU);
    sfdp_[0] = 0x53U; sfdp_[1] = 0x46U; sfdp_[2] = 0x44U; sfdp_[3] = 0x50U; /* "SFDP" */
    sfdp_[4] = 0x06U; sfdp_[5] = 0x01U; sfdp_[6] = 0x00U; sfdp_[7] = 0xFFU;
    /* Parameter header 0: JEDEC Basic Flash Parameter Table (0xFF00) at 0x000080 */
    sfdp_[8]  = 0x00U; sfdp_[9]  = 0x06U; sfdp_[10] = 0x01U; sfdp_[11] = 0x10U;
    sfdp_[12] = 0x80U; sfdp_[13] = 0x00U; sfdp_[14] = 0x00U; sfdp_[15] = 0xFFU;

    const std::uint32_t dword1 = 0xFFF320E5U; /* 4K erase=0x20, 3B/4B addr (bits 18:17 = 01), 1-1-4/1-4-4 */
    const std::uint64_t totalBits = static_cast<std::uint64_t>(data_.size()) * 8ULL;
    const std::uint32_t dword2 = static_cast<std::uint32_t>(totalBits - 1ULL);
    auto putLe32 = [&](std::size_t off, std::uint32_t v) {
        sfdp_[off + 0U] = static_cast<std::uint8_t>(v & 0xFFU);
        sfdp_[off + 1U] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
        sfdp_[off + 2U] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
        sfdp_[off + 3U] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
    };
    putLe32(0x80U, dword1);
    putLe32(0x84U, dword2);
}

void FlashHalSim::setCustomSfdp(const std::vector<std::uint8_t>& sfdp)
{
    sfdp_ = sfdp;
}

void FlashHalSim::armPowerLossAfterOps(std::uint64_t opsUntilCut, std::uint32_t seed)
{
    cutAtOp_ = (opsUntilCut > 0ULL) ? (opCount_ + opsUntilCut) : 0ULL;
    cutSeed_ = seed;
    powerCutTriggered_ = false;
}

void FlashHalSim::clearPowerLoss()
{
    cutAtOp_ = 0ULL;
    powerCutTriggered_ = false;
}

bool FlashHalSim::checkPowerCut(std::uint32_t offset, std::size_t len, bool isErase)
{
    if(powerCutTriggered_) {
        return true;
    }
    ++opCount_;
    if(cutAtOp_ != 0ULL && opCount_ >= cutAtOp_) {
        powerCutTriggered_ = true;
        /* Simulate realistic mid-operation partial corruption before power dies! */
        const std::size_t partial = (len > 1U) ? (1U + (cutSeed_ % (len - 1U))) : len;
        for(std::size_t i = 0; i < partial; ++i) {
            if(isErase) {
                /* Mid-erase: bits partially returning toward 1 */
                data_[offset + i] |= static_cast<std::uint8_t>(0x55U << (i & 1U));
            } else {
                /* Mid-program: torn bytes (partial 1->0) */
                data_[offset + i] &= static_cast<std::uint8_t>(0xAAU >> (i & 1U));
            }
        }
        return true;
    }
    return false;
}

FlashStatus FlashHalSim::readJedecId(JedecId& out) const
{
    out = jedec_;
    return FlashStatus::Ok;
}

FlashStatus FlashHalSim::readSfdp(std::uint32_t offset, std::uint8_t* dst, std::size_t len) const
{
    if(dst == nullptr) {
        return FlashStatus::InvalidArg;
    }
    if(static_cast<std::uint64_t>(offset) + static_cast<std::uint64_t>(len) > sfdp_.size()) {
        return FlashStatus::OutOfRange;
    }
    std::memcpy(dst, sfdp_.data() + offset, len);
    return FlashStatus::Ok;
}

FlashStatus FlashHalSim::read(std::uint32_t offset, std::uint8_t* dst, std::size_t len) const
{
    if(dst == nullptr && len > 0U) {
        return FlashStatus::InvalidArg;
    }
    if(static_cast<std::uint64_t>(offset) + static_cast<std::uint64_t>(len) > data_.size()) {
        return FlashStatus::OutOfRange;
    }
    if(len > 0U) {
        std::memcpy(dst, data_.data() + offset, len);
    }
    return FlashStatus::Ok;
}

FlashStatus FlashHalSim::program(std::uint32_t offset, const std::uint8_t* src, std::size_t len)
{
    if(src == nullptr && len > 0U) {
        return FlashStatus::InvalidArg;
    }
    if(static_cast<std::uint64_t>(offset) + static_cast<std::uint64_t>(len) > data_.size()) {
        return FlashStatus::OutOfRange;
    }
    if(len == 0U) {
        return FlashStatus::Ok;
    }
    /* Strict NOR semantics: cannot program a 0 bit back to 1 without erasing first! */
    for(std::size_t i = 0; i < len; ++i) {
        const std::uint8_t existing = data_[offset + i];
        const std::uint8_t desired = src[i];
        if((desired & ~existing) != 0U) {
            return FlashStatus::NotErased;
        }
    }
    if(checkPowerCut(offset, len, false)) {
        return FlashStatus::PowerLoss;
    }
    for(std::size_t i = 0; i < len; ++i) {
        data_[offset + i] &= src[i];
    }
    programBytes_ += len;
    return FlashStatus::Ok;
}

FlashStatus FlashHalSim::erase4k(std::uint32_t offset)
{
    if((offset % 4096U) != 0U) {
        return FlashStatus::AlignmentError;
    }
    if(static_cast<std::uint64_t>(offset) + 4096ULL > data_.size()) {
        return FlashStatus::OutOfRange;
    }
    if(checkPowerCut(offset, 4096U, true)) {
        return FlashStatus::PowerLoss;
    }
    std::memset(data_.data() + offset, 0xFF, 4096U);
    ++erase4kCount_;
    return FlashStatus::Ok;
}

FlashStatus FlashHalSim::erase64k(std::uint32_t offset)
{
    if((offset % 65536U) != 0U) {
        return FlashStatus::AlignmentError;
    }
    if(static_cast<std::uint64_t>(offset) + 65536ULL > data_.size()) {
        return FlashStatus::OutOfRange;
    }
    if(checkPowerCut(offset, 65536U, true)) {
        return FlashStatus::PowerLoss;
    }
    std::memset(data_.data() + offset, 0xFF, 65536U);
    ++erase64kCount_;
    return FlashStatus::Ok;
}

FlashStatus FlashHalSim::sync()
{
    if(powerCutTriggered_) {
        return FlashStatus::PowerLoss;
    }
    if(!backingFile_.empty()) {
        std::ofstream out(backingFile_, std::ios::binary | std::ios::trunc);
        if(!out.good()) {
            return FlashStatus::IoError;
        }
        out.write(reinterpret_cast<const char*>(data_.data()), static_cast<std::streamsize>(data_.size()));
        out.flush();
        if(!out.good()) {
            return FlashStatus::IoError;
        }
    }
    return FlashStatus::Ok;
}

} // namespace freescope::storage::sim
