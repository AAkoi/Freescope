#pragma once

#include "flash_hal.hpp"
#include "flash_layout.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

extern "C" {
#include "lfs.h"
}

namespace freescope::storage {

constexpr std::size_t kLfsMaxCacheBytes = 4096U;
constexpr std::size_t kLfsLookaheadBytes = 128U;

/* Zero-malloc static littlefs binding over a single FlashHal partition (SYSFS 4K or MEDIAFS 64K). */
class LfsPartitionGlue {
public:
    bool configure(FlashHal* hal, const PartitionEntry& part);

    lfs_t& lfs() { return lfs_; }
    const lfs_t& lfs() const { return lfs_; }
    const lfs_config& config() const { return cfg_; }
    const PartitionEntry& partition() const { return part_; }
    std::uint8_t* fileBuffer() { return fileBuf_.data(); }
    bool configured() const { return configured_; }

private:
    static int bdRead(const lfs_config* c, lfs_block_t block, lfs_off_t off, void* buffer, lfs_size_t size);
    static int bdProg(const lfs_config* c, lfs_block_t block, lfs_off_t off, const void* buffer, lfs_size_t size);
    static int bdErase(const lfs_config* c, lfs_block_t block);
    static int bdSync(const lfs_config* c);

    FlashHal* hal_ = nullptr;
    PartitionEntry part_{};
    lfs_t lfs_{};
    lfs_config cfg_{};
    alignas(8) std::array<std::uint8_t, kLfsMaxCacheBytes> readBuf_{};
    alignas(8) std::array<std::uint8_t, kLfsMaxCacheBytes> progBuf_{};
    alignas(8) std::array<std::uint8_t, kLfsMaxCacheBytes> fileBuf_{};
    alignas(8) std::array<std::uint8_t, kLfsLookaheadBytes> lookaheadBuf_{};
    bool configured_ = false;
};

} // namespace freescope::storage
