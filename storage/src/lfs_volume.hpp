#pragma once

#include "lfs_glue.hpp"

#include <cstddef>
#include <cstdint>

namespace freescope::storage {

enum class VolumeStatus : std::uint8_t {
    Ok = 0,
    NotMounted,
    InvalidArg,
    NotFound,
    AlreadyExists,
    NoSpace,
    QuotaExceeded,
    IoError,
    NameTooLong,
    CorruptNeedsManualFormat,
};

struct FsStatInfo {
    std::uint64_t totalBytes = 0;
    std::uint64_t usedBytes = 0;
    std::uint64_t freeBytes = 0;
    std::uint32_t totalBlocks = 0;
    std::uint32_t usedBlocks = 0;
    std::uint32_t blockSize = 0;
};

struct DirEntryInfo {
    char name[256]{};
    std::uint64_t size = 0;
    bool isDir = false;
};

/* Freestanding littlefs volume wrapper (zero heap allocation, >=10% free quota floor, atomic .tmp->rename). */
class LfsVolume {
public:
    /* Mounts volume. When autoFormatIfBlank==true, ONLY formats if blocks 0 & 1 are verified 100% erased (0xFF);
       never formats a populated or transiently unreadable volume! */
    VolumeStatus mount(FlashHal* hal, const PartitionEntry& part, bool autoFormatIfBlank = true,
                       bool* outFormatted = nullptr);
    VolumeStatus unmount();
    bool mounted() const { return mounted_; }

    VolumeStatus statFs(FsStatInfo& out) const;
    VolumeStatus mkdir(const char* path);
    VolumeStatus cleanupTmpRecursive(const char* rootPath = "/");

    /* Power-loss safe atomic write: writes <path>.tmp -> sync -> verify size -> rename.
       Rejects user paths ending in ".tmp"; enforces >= 10% free block reserve. */
    VolumeStatus writeFileAtomic(const char* path, const std::uint8_t* data, std::size_t len);
    VolumeStatus readFile(const char* path, std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen);
    VolumeStatus readFileRange(const char* path, std::uint64_t offset,
                               std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen);
    VolumeStatus remove(const char* path);
    VolumeStatus rename(const char* oldPath, const char* newPath);
    VolumeStatus statFile(const char* path, std::uint64_t& outSize, bool& outIsDir);
    VolumeStatus listDir(const char* dirPath, std::uint32_t cursor,
                         DirEntryInfo* outEntries, std::size_t maxEntries,
                         std::size_t& outCount, std::uint32_t& outNextCursor, bool& outEof);

    /* Free reserve floor is clamped to [10, 50]% (cannot bypass the mandatory 10% safety floor). */
    void setFreeReservePercent(std::uint8_t pct);
    std::uint8_t freeReservePercent() const { return reservePercent_; }

private:
    static bool endsWithTmp(const char* name);
    static VolumeStatus mapLfsErr(int err);
    static bool isPartitionBlank(const FlashHal& hal, const PartitionEntry& part);
    bool hasQuotaForBlocks(std::uint64_t neededBlocks) const;
    bool hasQuotaForWrite(std::size_t bytes) const;

    mutable LfsPartitionGlue glue_{};
    bool mounted_ = false;
    std::uint8_t reservePercent_ = 10U;
};

} // namespace freescope::storage
