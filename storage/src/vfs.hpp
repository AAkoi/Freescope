#pragma once

#include "lfs_volume.hpp"
#include "name_rules.hpp"

#include <cstddef>
#include <cstdint>

namespace freescope::storage {

enum class VfsStatus : std::uint8_t {
    Ok = 0,
    InvalidPath,
    NotFound,
    AlreadyExists,
    NoSpace,
    QuotaExceeded,
    ReadOnly,
    Offline,
    Busy,
    IoError,
    CrcError,
    NameTooLong,
    SessionReset,
};

struct VfsStatFs {
    bool online = false;
    bool readOnly = false;
    std::uint64_t totalBytes = 0;
    std::uint64_t freeBytes = 0;
};

struct VfsFileStat {
    std::uint64_t size = 0;
    bool isDir = false;
    std::uint64_t mtimeUnix = 0;
};

struct VfsDirEntry {
    char name[256]{};
    std::uint64_t size = 0;
    bool isDir = false;
    std::uint64_t mtimeUnix = 0;
};

/* Unified Volume interface implemented by both LfsVolumeAdapter (/int) and RemoteVolume (/sd). */
class IVolume {
public:
    virtual ~IVolume() = default;
    virtual bool isOnline() const = 0;
    virtual VfsStatus statFs(VfsStatFs& out) = 0;
    virtual VfsStatus stat(const char* relPath, VfsFileStat& out) = 0;
    virtual VfsStatus listDir(const char* relPath, std::uint32_t cursor,
                              VfsDirEntry* outEntries, std::size_t maxEntries,
                              std::size_t& outCount, std::uint32_t& outNextCursor, bool& outEof) = 0;
    virtual VfsStatus mkdir(const char* relPath) = 0;
    virtual VfsStatus writeAtomic(const char* relPath, const std::uint8_t* data, std::size_t len) = 0;
    virtual VfsStatus readRange(const char* relPath, std::uint64_t offset,
                                std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen) = 0;
    virtual VfsStatus rename(const char* oldRel, const char* newRel) = 0;
    virtual VfsStatus remove(const char* relPath) = 0;
};

/* Adapter exposing an LfsVolume as an IVolume (zero heap allocation). */
class LfsVolumeAdapter final : public IVolume {
public:
    explicit LfsVolumeAdapter(LfsVolume* vol = nullptr) : vol_(vol) {}
    void bind(LfsVolume* vol) { vol_ = vol; }

    bool isOnline() const override;
    VfsStatus statFs(VfsStatFs& out) override;
    VfsStatus stat(const char* relPath, VfsFileStat& out) override;
    VfsStatus listDir(const char* relPath, std::uint32_t cursor,
                      VfsDirEntry* outEntries, std::size_t maxEntries,
                      std::size_t& outCount, std::uint32_t& outNextCursor, bool& outEof) override;
    VfsStatus mkdir(const char* relPath) override;
    VfsStatus writeAtomic(const char* relPath, const std::uint8_t* data, std::size_t len) override;
    VfsStatus readRange(const char* relPath, std::uint64_t offset,
                        std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen) override;
    VfsStatus rename(const char* oldRel, const char* newRel) override;
    VfsStatus remove(const char* relPath) override;

private:
    static VfsStatus mapStatus(VolumeStatus st);
    LfsVolume* vol_ = nullptr;
};

enum class SavePolicy : std::uint8_t {
    AutoPreferSd = 0, /* Use /sd when online & writable, else fall back to /int */
    InternalOnly = 1,
    SdOnly = 2,
};

/* Unified VFS router (/int | int: -> internal Flash MEDIAFS, /sd | sd: -> STM32 SD via FSRPC).
 * Supports streaming cross-volume copy/move (using caller-supplied chunk buffer, atomic .tmp->rename,
 * case-insensitive collision auto-suffix `_1`, zero half-files on failure). */
class VfsRouter {
public:
    void mountInternal(IVolume* vol) { intVol_ = vol; }
    void mountSd(IVolume* vol) { sdVol_ = vol; }

    /* Normalize and split "/int/shots/a.png" or "int:/shots/a.png" or "sd:/Freescope/a.png". */
    bool resolve(const char* fullPath, IVolume*& outVol, bool& outIsSd,
                 char outRel[256]) const;

    VfsStatus statFs(bool sd, VfsStatFs& out);
    VfsStatus stat(const char* fullPath, VfsFileStat& out);
    VfsStatus listDir(const char* fullPath, std::uint32_t cursor,
                      VfsDirEntry* outEntries, std::size_t maxEntries,
                      std::size_t& outCount, std::uint32_t& outNextCursor, bool& outEof);
    VfsStatus mkdir(const char* fullPath);
    VfsStatus writeAtomic(const char* fullPath, const std::uint8_t* data, std::size_t len);
    VfsStatus readRange(const char* fullPath, std::uint64_t offset,
                        std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen);
    VfsStatus rename(const char* oldFull, const char* newFull);
    VfsStatus remove(const char* fullPath);

    /* Cross-volume copy (or move when removeSrc==true).
     * Automatically appends `_1`, `_2`... if destination collides (case-insensitive) when autoRenameOnConflict==true.
     * Writes final chosen destination path into `outFinalDst` (optional). */
    VfsStatus copyFile(const char* srcFull, const char* dstFull,
                       std::uint8_t* scratchBuf, std::size_t scratchCap,
                       bool removeSrc = false, bool autoRenameOnConflict = true,
                       char* outFinalDst = nullptr, std::size_t outFinalCap = 0);

    /* Resolve save target prefix ("/sd/Freescope" or "/int") according to SavePolicy. */
    VfsStatus selectSaveRoot(SavePolicy policy, char outRoot[64]);

private:
    IVolume* intVol_ = nullptr;
    IVolume* sdVol_ = nullptr;
};

} // namespace freescope::storage
