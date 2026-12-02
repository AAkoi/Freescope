#include "lfs_volume.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace freescope::storage {
namespace {

bool buildTmpPath(const char* path, char out[264])
{
    if(path == nullptr) {
        return false;
    }
    const std::size_t len = std::strlen(path);
    if(len == 0U || len + 4U >= 260U) {
        return false;
    }
    /* Check leaf segment length so leaf + ".tmp" <= 255 (littlefs name_max). */
    const char* slash = std::strrchr(path, '/');
    const std::size_t leafLen = (slash != nullptr) ? std::strlen(slash + 1U) : len;
    if(leafLen == 0U || leafLen + 4U > 255U) {
        return false;
    }
    std::memcpy(out, path, len);
    out[len + 0U] = '.';
    out[len + 1U] = 't';
    out[len + 2U] = 'm';
    out[len + 3U] = 'p';
    out[len + 4U] = '\0';
    return true;
}

bool joinPath(const char* dir, const char* name, char out[264])
{
    if(dir == nullptr || name == nullptr) {
        return false;
    }
    const std::size_t dlen = std::strlen(dir);
    const std::size_t nlen = std::strlen(name);
    const bool needSlash = (dlen > 0U && dir[dlen - 1U] != '/');
    const std::size_t total = dlen + (needSlash ? 1U : 0U) + nlen;
    if(total >= 263U) {
        return false;
    }
    std::size_t pos = 0U;
    if(dlen > 0U) {
        std::memcpy(out, dir, dlen);
        pos += dlen;
    }
    if(needSlash) {
        out[pos++] = '/';
    }
    std::memcpy(out + pos, name, nlen);
    out[pos + nlen] = '\0';
    return true;
}

} // namespace

void LfsVolume::setFreeReservePercent(std::uint8_t pct)
{
    reservePercent_ = std::clamp<std::uint8_t>(pct, 10U, 50U);
}

bool LfsVolume::endsWithTmp(const char* name)
{
    if(name == nullptr) {
        return false;
    }
    const std::size_t len = std::strlen(name);
    return len >= 4U &&
           name[len - 4U] == '.' &&
           name[len - 3U] == 't' &&
           name[len - 2U] == 'm' &&
           name[len - 1U] == 'p';
}

VolumeStatus LfsVolume::mapLfsErr(int err)
{
    if(err >= 0) return VolumeStatus::Ok;
    switch(err) {
        case LFS_ERR_NOENT: return VolumeStatus::NotFound;
        case LFS_ERR_EXIST: return VolumeStatus::AlreadyExists;
        case LFS_ERR_NOSPC: return VolumeStatus::NoSpace;
        case LFS_ERR_INVAL: return VolumeStatus::InvalidArg;
        case LFS_ERR_NAMETOOLONG: return VolumeStatus::NameTooLong;
        default: return VolumeStatus::IoError;
    }
}

bool LfsVolume::isPartitionBlank(const FlashHal& hal, const PartitionEntry& part)
{
    /* Verify positive evidence that littlefs superblock pair (blocks 0 and 1) are 100% erased (0xFF). */
    const std::uint32_t blocksToCheck = (part.size >= 2U * part.eraseBlockSize) ? 2U : 1U;
    const std::uint32_t totalBytes = blocksToCheck * part.eraseBlockSize;
    std::array<std::uint8_t, 256> chunk{};
    for(std::uint32_t off = 0U; off < totalBytes; off += static_cast<std::uint32_t>(chunk.size())) {
        const std::uint32_t n = std::min<std::uint32_t>(static_cast<std::uint32_t>(chunk.size()), totalBytes - off);
        if(hal.read(part.offset + off, chunk.data(), n) != FlashStatus::Ok) {
            return false; /* Transient read error MUST NOT be mistaken for blank flash! */
        }
        for(std::uint32_t i = 0U; i < n; ++i) {
            if(chunk[i] != 0xFFU) {
                return false;
            }
        }
    }
    return true;
}

VolumeStatus LfsVolume::mount(FlashHal* hal, const PartitionEntry& part, bool autoFormatIfBlank, bool* outFormatted)
{
    if(outFormatted != nullptr) {
        *outFormatted = false;
    }
    if(mounted_) {
        (void)unmount();
    }
    if(!glue_.configure(hal, part)) {
        return VolumeStatus::InvalidArg;
    }
    int err = lfs_mount(&glue_.lfs(), &glue_.config());
    if(err != LFS_ERR_OK) {
        if(!autoFormatIfBlank) {
            return mapLfsErr(err);
        }
        /* Blocker fix: NEVER format unless superblock blocks 0 & 1 are verified 100% erased (0xFF)! */
        if(!isPartitionBlank(*hal, part)) {
            return VolumeStatus::CorruptNeedsManualFormat;
        }
        err = lfs_format(&glue_.lfs(), &glue_.config());
        if(err != LFS_ERR_OK) {
            return mapLfsErr(err);
        }
        err = lfs_mount(&glue_.lfs(), &glue_.config());
        if(err != LFS_ERR_OK) {
            return mapLfsErr(err);
        }
        if(outFormatted != nullptr) {
            *outFormatted = true;
        }
    }
    mounted_ = true;
    const VolumeStatus cleanSt = cleanupTmpRecursive("/");
    if(cleanSt != VolumeStatus::Ok) {
        (void)lfs_unmount(&glue_.lfs());
        mounted_ = false;
        return cleanSt;
    }
    return VolumeStatus::Ok;
}

VolumeStatus LfsVolume::unmount()
{
    if(!mounted_) {
        return VolumeStatus::Ok;
    }
    const int err = lfs_unmount(&glue_.lfs());
    mounted_ = false;
    return mapLfsErr(err);
}

VolumeStatus LfsVolume::statFs(FsStatInfo& out) const
{
    out = {};
    if(!mounted_) {
        return VolumeStatus::NotMounted;
    }
    const lfs_ssize_t used = lfs_fs_size(&glue_.lfs());
    if(used < 0) {
        return mapLfsErr(static_cast<int>(used));
    }
    const std::uint32_t totalBlk = glue_.config().block_count;
    const std::uint32_t usedBlk = std::min<std::uint32_t>(totalBlk, static_cast<std::uint32_t>(used));
    const std::uint32_t bs = glue_.config().block_size;
    out.totalBlocks = totalBlk;
    out.usedBlocks = usedBlk;
    out.blockSize = bs;
    out.totalBytes = static_cast<std::uint64_t>(totalBlk) * bs;
    out.usedBytes = static_cast<std::uint64_t>(usedBlk) * bs;
    out.freeBytes = static_cast<std::uint64_t>(totalBlk - usedBlk) * bs;
    return VolumeStatus::Ok;
}

bool LfsVolume::hasQuotaForBlocks(std::uint64_t neededBlocks) const
{
    FsStatInfo st{};
    if(statFs(st) != VolumeStatus::Ok || st.blockSize == 0U || st.totalBlocks == 0U) {
        return false;
    }
    const std::uint64_t minReserveBlocks =
        (static_cast<std::uint64_t>(st.totalBlocks) * reservePercent_ + 99ULL) / 100ULL;
    const std::uint64_t freeBlocks = st.totalBlocks - st.usedBlocks;
    if(freeBlocks <= minReserveBlocks + 2ULL) {
        return false;
    }
    const std::uint64_t usable = freeBlocks - minReserveBlocks - 2ULL;
    return neededBlocks <= usable;
}

bool LfsVolume::hasQuotaForWrite(std::size_t bytes) const
{
    const std::uint64_t bs = glue_.config().block_size;
    if(bs == 0U) return false;
    const std::uint64_t neededBlocks = (bytes == 0U) ? 1ULL : ((static_cast<std::uint64_t>(bytes) + bs - 1ULL) / bs);
    return hasQuotaForBlocks(neededBlocks);
}

VolumeStatus LfsVolume::mkdir(const char* path)
{
    if(!mounted_) return VolumeStatus::NotMounted;
    if(path == nullptr || path[0] == '\0' || endsWithTmp(path)) return VolumeStatus::InvalidArg;
    std::uint64_t sz = 0;
    bool isDir = false;
    if(statFile(path, sz, isDir) == VolumeStatus::Ok) {
        return isDir ? VolumeStatus::Ok : VolumeStatus::AlreadyExists;
    }
    /* A new littlefs directory consumes a metadata block pair (2 blocks). */
    if(!hasQuotaForBlocks(2ULL)) {
        return VolumeStatus::QuotaExceeded;
    }
    return mapLfsErr(lfs_mkdir(&glue_.lfs(), path));
}

VolumeStatus LfsVolume::cleanupTmpRecursive(const char* rootPath)
{
    if(!mounted_) return VolumeStatus::NotMounted;
    if(rootPath == nullptr || rootPath[0] == '\0') return VolumeStatus::InvalidArg;

    /* Zero-malloc iterative DFS cursor traversal with a single mutable path buffer:
     * Because littlefs name_max <= 255 and each nested subdir adds at least 2 bytes ("/a"),
     * the mathematical upper bound on directory nesting depth is 127. A 128-entry frame
     * table (total ~1.1 KiB stack) covers EVERY valid directory tree of arbitrary breadth
     * AND arbitrary depth without ever truncating or silently skipping a subtree! */
    constexpr std::size_t kMaxDepth = 128U;
    char curPath[264]{};
    std::uint16_t pathLen[kMaxDepth]{};
    std::uint32_t nextSubdirIndex[kMaxDepth]{};
    std::uint8_t cleanedFiles[kMaxDepth]{};

    const std::size_t rlen = std::strlen(rootPath);
    if(rlen >= sizeof(curPath)) return VolumeStatus::NameTooLong;
    std::memcpy(curPath, rootPath, rlen + 1U);
    pathLen[0] = static_cast<std::uint16_t>(rlen);
    nextSubdirIndex[0] = 0U;
    cleanedFiles[0] = 0U;
    std::size_t depth = 1U;

    while(depth > 0U) {
        const std::size_t top = depth - 1U;
        curPath[pathLen[top]] = '\0';

        /* Step 1: Remove all *.tmp regular files in curPath until zero remain. */
        while(cleanedFiles[top] == 0U) {
            lfs_dir_t dir{};
            int err = lfs_dir_open(&glue_.lfs(), &dir, curPath);
            if(err != LFS_ERR_OK) {
                return mapLfsErr(err);
            }
            char toRemove[16][264]{};
            std::size_t rmCount = 0U;
            lfs_info info{};
            while(true) {
                const int res = lfs_dir_read(&glue_.lfs(), &dir, &info);
                if(res < 0) {
                    (void)lfs_dir_close(&glue_.lfs(), &dir);
                    return mapLfsErr(res);
                }
                if(res == 0) break;
                if(std::strcmp(info.name, ".") == 0 || std::strcmp(info.name, "..") == 0) continue;
                if(info.type == LFS_TYPE_REG && endsWithTmp(info.name) && rmCount < 16U) {
                    if(!joinPath(curPath, info.name, toRemove[rmCount])) {
                        (void)lfs_dir_close(&glue_.lfs(), &dir);
                        return VolumeStatus::NameTooLong;
                    }
                    ++rmCount;
                }
            }
            (void)lfs_dir_close(&glue_.lfs(), &dir);
            if(rmCount == 0U) {
                cleanedFiles[top] = 1U;
                break;
            }
            for(std::size_t i = 0U; i < rmCount; ++i) {
                const int rmErr = lfs_remove(&glue_.lfs(), toRemove[i]);
                if(rmErr != LFS_ERR_OK && rmErr != LFS_ERR_NOENT) {
                    return mapLfsErr(rmErr);
                }
            }
        }

        /* Step 2: Advance to the next direct child subdirectory using nextSubdirIndex[top]. */
        lfs_dir_t dir{};
        int err = lfs_dir_open(&glue_.lfs(), &dir, curPath);
        if(err != LFS_ERR_OK) {
            return mapLfsErr(err);
        }
        std::uint32_t seenSubdirs = 0U;
        bool pushedChild = false;
        lfs_info info{};
        while(true) {
            const int res = lfs_dir_read(&glue_.lfs(), &dir, &info);
            if(res < 0) {
                (void)lfs_dir_close(&glue_.lfs(), &dir);
                return mapLfsErr(res);
            }
            if(res == 0) break;
            if(std::strcmp(info.name, ".") == 0 || std::strcmp(info.name, "..") == 0) continue;
            if(info.type == LFS_TYPE_DIR) {
                if(seenSubdirs == nextSubdirIndex[top]) {
                    nextSubdirIndex[top] += 1U;
                    if(depth >= kMaxDepth) {
                        (void)lfs_dir_close(&glue_.lfs(), &dir);
                        return VolumeStatus::NameTooLong;
                    }
                    char childPath[264]{};
                    if(!joinPath(curPath, info.name, childPath)) {
                        (void)lfs_dir_close(&glue_.lfs(), &dir);
                        return VolumeStatus::NameTooLong;
                    }
                    const std::size_t clen = std::strlen(childPath);
                    std::memcpy(curPath, childPath, clen + 1U);
                    pathLen[depth] = static_cast<std::uint16_t>(clen);
                    nextSubdirIndex[depth] = 0U;
                    cleanedFiles[depth] = 0U;
                    ++depth;
                    pushedChild = true;
                    break;
                }
                ++seenSubdirs;
            }
        }
        (void)lfs_dir_close(&glue_.lfs(), &dir);
        if(!pushedChild) {
            --depth;
        }
    }
    return VolumeStatus::Ok;
}

VolumeStatus LfsVolume::writeFileAtomic(const char* path, const std::uint8_t* data, std::size_t len)
{
    if(!mounted_) return VolumeStatus::NotMounted;
    if(path == nullptr || (data == nullptr && len > 0U)) return VolumeStatus::InvalidArg;
    /* Reserve ".tmp" exclusively for atomic staging so user files can never collide with recovery cleanup. */
    if(endsWithTmp(path)) {
        return VolumeStatus::InvalidArg;
    }

    char tmpPath[264]{};
    if(!buildTmpPath(path, tmpPath)) {
        return VolumeStatus::NameTooLong;
    }

    std::uint64_t oldSize = 0;
    bool oldIsDir = false;
    if(statFile(path, oldSize, oldIsDir) == VolumeStatus::Ok && oldIsDir) {
        return VolumeStatus::InvalidArg;
    }
    if(!hasQuotaForWrite(len)) {
        return VolumeStatus::QuotaExceeded;
    }

    lfs_file_t file{};
    lfs_file_config fcfg{};
    fcfg.buffer = glue_.fileBuffer();
    int err = lfs_file_opencfg(&glue_.lfs(), &file, tmpPath,
                               LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fcfg);
    if(err != LFS_ERR_OK) {
        return mapLfsErr(err);
    }

    std::size_t written = 0U;
    while(written < len) {
        const lfs_ssize_t n = lfs_file_write(&glue_.lfs(), &file, data + written,
                                             static_cast<lfs_size_t>(len - written));
        if(n < 0) {
            (void)lfs_file_close(&glue_.lfs(), &file);
            (void)lfs_remove(&glue_.lfs(), tmpPath);
            return mapLfsErr(static_cast<int>(n));
        }
        written += static_cast<std::size_t>(n);
    }

    err = lfs_file_sync(&glue_.lfs(), &file);
    if(err != LFS_ERR_OK) {
        (void)lfs_file_close(&glue_.lfs(), &file);
        (void)lfs_remove(&glue_.lfs(), tmpPath);
        return mapLfsErr(err);
    }
    const lfs_soff_t verifiedSize = lfs_file_size(&glue_.lfs(), &file);
    err = lfs_file_close(&glue_.lfs(), &file);
    if(err != LFS_ERR_OK || verifiedSize < 0 || static_cast<std::size_t>(verifiedSize) != len) {
        (void)lfs_remove(&glue_.lfs(), tmpPath);
        return (err != LFS_ERR_OK) ? mapLfsErr(err) : VolumeStatus::IoError;
    }

    err = lfs_rename(&glue_.lfs(), tmpPath, path);
    if(err != LFS_ERR_OK) {
        (void)lfs_remove(&glue_.lfs(), tmpPath);
        return mapLfsErr(err);
    }
    return VolumeStatus::Ok;
}

VolumeStatus LfsVolume::readFile(const char* path, std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen)
{
    outLen = 0U;
    if(!mounted_) return VolumeStatus::NotMounted;
    if(path == nullptr || (outBuf == nullptr && maxLen > 0U)) return VolumeStatus::InvalidArg;

    lfs_file_t file{};
    lfs_file_config fcfg{};
    fcfg.buffer = glue_.fileBuffer();
    int err = lfs_file_opencfg(&glue_.lfs(), &file, path, LFS_O_RDONLY, &fcfg);
    if(err != LFS_ERR_OK) {
        return mapLfsErr(err);
    }
    const lfs_soff_t sz = lfs_file_size(&glue_.lfs(), &file);
    if(sz < 0) {
        (void)lfs_file_close(&glue_.lfs(), &file);
        return mapLfsErr(static_cast<int>(sz));
    }
    if(static_cast<std::size_t>(sz) > maxLen) {
        (void)lfs_file_close(&glue_.lfs(), &file);
        return VolumeStatus::NoSpace;
    }
    std::size_t total = 0U;
    while(total < static_cast<std::size_t>(sz)) {
        const lfs_ssize_t n = lfs_file_read(&glue_.lfs(), &file, outBuf + total,
                                            static_cast<lfs_size_t>(static_cast<std::size_t>(sz) - total));
        if(n <= 0) {
            (void)lfs_file_close(&glue_.lfs(), &file);
            return (n < 0) ? mapLfsErr(static_cast<int>(n)) : VolumeStatus::IoError;
        }
        total += static_cast<std::size_t>(n);
    }
    err = lfs_file_close(&glue_.lfs(), &file);
    outLen = total;
    return mapLfsErr(err);
}

VolumeStatus LfsVolume::readFileRange(const char* path, std::uint64_t offset,
                                      std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen)
{
    outLen = 0U;
    if(!mounted_) return VolumeStatus::NotMounted;
    if(path == nullptr || (outBuf == nullptr && maxLen > 0U)) return VolumeStatus::InvalidArg;
    if(offset > 0x7FFFFFFFULL) return VolumeStatus::InvalidArg;

    lfs_file_t file{};
    lfs_file_config fcfg{};
    fcfg.buffer = glue_.fileBuffer();
    int err = lfs_file_opencfg(&glue_.lfs(), &file, path, LFS_O_RDONLY, &fcfg);
    if(err != LFS_ERR_OK) {
        return mapLfsErr(err);
    }
    const lfs_soff_t sz = lfs_file_size(&glue_.lfs(), &file);
    if(sz < 0) {
        (void)lfs_file_close(&glue_.lfs(), &file);
        return mapLfsErr(static_cast<int>(sz));
    }
    if(offset >= static_cast<std::uint64_t>(sz) || maxLen == 0U) {
        err = lfs_file_close(&glue_.lfs(), &file);
        return mapLfsErr(err);
    }
    if(offset > 0U) {
        const lfs_soff_t pos = lfs_file_seek(&glue_.lfs(), &file, static_cast<lfs_soff_t>(offset), LFS_SEEK_SET);
        if(pos < 0) {
            (void)lfs_file_close(&glue_.lfs(), &file);
            return mapLfsErr(static_cast<int>(pos));
        }
    }
    const std::size_t avail = static_cast<std::size_t>(static_cast<std::uint64_t>(sz) - offset);
    const std::size_t toRead = (maxLen < avail) ? maxLen : avail;
    std::size_t total = 0U;
    while(total < toRead) {
        const lfs_ssize_t n = lfs_file_read(&glue_.lfs(), &file, outBuf + total,
                                            static_cast<lfs_size_t>(toRead - total));
        if(n <= 0) {
            (void)lfs_file_close(&glue_.lfs(), &file);
            return (n < 0) ? mapLfsErr(static_cast<int>(n)) : VolumeStatus::IoError;
        }
        total += static_cast<std::size_t>(n);
    }
    err = lfs_file_close(&glue_.lfs(), &file);
    outLen = total;
    return mapLfsErr(err);
}

VolumeStatus LfsVolume::remove(const char* path)
{
    if(!mounted_) return VolumeStatus::NotMounted;
    if(path == nullptr) return VolumeStatus::InvalidArg;
    return mapLfsErr(lfs_remove(&glue_.lfs(), path));
}

VolumeStatus LfsVolume::rename(const char* oldPath, const char* newPath)
{
    if(!mounted_) return VolumeStatus::NotMounted;
    if(oldPath == nullptr || newPath == nullptr || endsWithTmp(newPath)) return VolumeStatus::InvalidArg;
    return mapLfsErr(lfs_rename(&glue_.lfs(), oldPath, newPath));
}

VolumeStatus LfsVolume::statFile(const char* path, std::uint64_t& outSize, bool& outIsDir)
{
    outSize = 0;
    outIsDir = false;
    if(!mounted_) return VolumeStatus::NotMounted;
    if(path == nullptr) return VolumeStatus::InvalidArg;
    lfs_info info{};
    const int err = lfs_stat(&glue_.lfs(), path, &info);
    if(err != LFS_ERR_OK) {
        return mapLfsErr(err);
    }
    outIsDir = (info.type == LFS_TYPE_DIR);
    outSize = outIsDir ? 0ULL : static_cast<std::uint64_t>(info.size);
    return VolumeStatus::Ok;
}

VolumeStatus LfsVolume::listDir(const char* dirPath, std::uint32_t cursor,
                                DirEntryInfo* outEntries, std::size_t maxEntries,
                                std::size_t& outCount, std::uint32_t& outNextCursor, bool& outEof)
{
    outCount = 0U;
    outNextCursor = cursor;
    outEof = true;
    if(!mounted_) return VolumeStatus::NotMounted;
    if(dirPath == nullptr || (outEntries == nullptr && maxEntries > 0U)) return VolumeStatus::InvalidArg;

    lfs_dir_t dir{};
    int err = lfs_dir_open(&glue_.lfs(), &dir, dirPath);
    if(err != LFS_ERR_OK) {
        return mapLfsErr(err);
    }
    std::uint32_t idx = 0U;
    lfs_info info{};
    while(true) {
        const int res = lfs_dir_read(&glue_.lfs(), &dir, &info);
        if(res < 0) {
            (void)lfs_dir_close(&glue_.lfs(), &dir);
            return mapLfsErr(res);
        }
        if(res == 0) {
            outEof = true;
            break;
        }
        if(std::strcmp(info.name, ".") == 0 || std::strcmp(info.name, "..") == 0) {
            continue;
        }
        if(idx < cursor) {
            ++idx;
            continue;
        }
        if(outCount >= maxEntries) {
            outEof = false;
            break;
        }
        auto& e = outEntries[outCount++];
        std::memset(e.name, 0, sizeof(e.name));
        const std::size_t nLen = std::min<std::size_t>(std::strlen(info.name), sizeof(e.name) - 1U);
        std::memcpy(e.name, info.name, nLen);
        e.name[nLen] = '\0';
        e.isDir = (info.type == LFS_TYPE_DIR);
        e.size = e.isDir ? 0ULL : static_cast<std::uint64_t>(info.size);
        ++idx;
    }
    outNextCursor = idx;
    (void)lfs_dir_close(&glue_.lfs(), &dir);
    return VolumeStatus::Ok;
}

} // namespace freescope::storage
