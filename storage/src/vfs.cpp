#include "vfs.hpp"

#include <cstring>

namespace freescope::storage {
namespace {

void formatUint(std::uint32_t v, char out[16])
{
    char tmp[16]{};
    std::size_t n = 0U;
    do {
        tmp[n++] = static_cast<char>('0' + (v % 10U));
        v /= 10U;
    } while(v != 0U && n < sizeof(tmp));
    for(std::size_t i = 0U; i < n; ++i) out[i] = tmp[n - 1U - i];
    out[n] = '\0';
}

bool appendBuf(char* dst, std::size_t cap, std::size_t& pos, const char* s)
{
    const std::size_t n = std::strlen(s);
    if(pos + n + 1U > cap) return false;
    std::memcpy(dst + pos, s, n);
    pos += n;
    dst[pos] = '\0';
    return true;
}

char toLowerAscii(char c)
{
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool eqIgnoreCaseAscii(const char* a, const char* b)
{
    while(*a != '\0' && *b != '\0') {
        if(toLowerAscii(*a) != toLowerAscii(*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

bool splitDirAndBase(const char* relPath, char outDir[256], char outBase[256])
{
    const std::size_t n = std::strlen(relPath);
    if(n == 0U || n >= 256U || relPath[0] != '/') return false;
    std::size_t lastSlash = 0U;
    for(std::size_t i = 0; i < n; ++i) {
        if(relPath[i] == '/') lastSlash = i;
    }
    if(lastSlash == 0U) {
        outDir[0] = '/';
        outDir[1] = '\0';
    }
    else {
        std::memcpy(outDir, relPath, lastSlash);
        outDir[lastSlash] = '\0';
    }
    const std::size_t blen = n - lastSlash - 1U;
    if(blen == 0U || blen >= 256U) return false;
    std::memcpy(outBase, relPath + lastSlash + 1U, blen + 1U);
    return true;
}

bool dirHasCaseInsensitiveName(IVolume* vol, const char* dirPath, const char* name)
{
    VfsDirEntry entries[16]{};
    std::uint32_t cur = 0U;
    bool eof = false;
    while(!eof) {
        std::size_t count = 0U;
        std::uint32_t nextCur = 0U;
        if(vol->listDir(dirPath, cur, entries, 16U, count, nextCur, eof) != VfsStatus::Ok) {
            return false;
        }
        for(std::size_t i = 0; i < count; ++i) {
            if(eqIgnoreCaseAscii(entries[i].name, name)) return true;
        }
        if(count == 0U && !eof) break;
        cur = nextCur;
    }
    return false;
}

} // namespace

VfsStatus LfsVolumeAdapter::mapStatus(VolumeStatus st)
{
    switch(st) {
        case VolumeStatus::Ok: return VfsStatus::Ok;
        case VolumeStatus::NotMounted: return VfsStatus::Offline;
        case VolumeStatus::InvalidArg: return VfsStatus::InvalidPath;
        case VolumeStatus::NotFound: return VfsStatus::NotFound;
        case VolumeStatus::AlreadyExists: return VfsStatus::AlreadyExists;
        case VolumeStatus::NoSpace: return VfsStatus::NoSpace;
        case VolumeStatus::QuotaExceeded: return VfsStatus::QuotaExceeded;
        case VolumeStatus::NameTooLong: return VfsStatus::NameTooLong;
        case VolumeStatus::IoError:
        case VolumeStatus::CorruptNeedsManualFormat:
        default: return VfsStatus::IoError;
    }
}

bool LfsVolumeAdapter::isOnline() const
{
    return vol_ != nullptr && vol_->mounted();
}

VfsStatus LfsVolumeAdapter::statFs(VfsStatFs& out)
{
    out = {};
    if(!isOnline()) return VfsStatus::Offline;
    FsStatInfo st{};
    const VolumeStatus rc = vol_->statFs(st);
    if(rc != VolumeStatus::Ok) return mapStatus(rc);
    out.online = true;
    out.readOnly = false;
    out.totalBytes = st.totalBytes;
    out.freeBytes = st.freeBytes;
    return VfsStatus::Ok;
}

VfsStatus LfsVolumeAdapter::stat(const char* relPath, VfsFileStat& out)
{
    out = {};
    if(!isOnline()) return VfsStatus::Offline;
    if(!isValidVolumePath(relPath)) return VfsStatus::InvalidPath;
    return mapStatus(vol_->statFile(relPath, out.size, out.isDir));
}

VfsStatus LfsVolumeAdapter::listDir(const char* relPath, std::uint32_t cursor,
                                    VfsDirEntry* outEntries, std::size_t maxEntries,
                                    std::size_t& outCount, std::uint32_t& outNextCursor, bool& outEof)
{
    outCount = 0U;
    outNextCursor = cursor;
    outEof = true;
    if(!isOnline()) return VfsStatus::Offline;
    if(!isValidVolumePath(relPath)) return VfsStatus::InvalidPath;
    if(maxEntries == 0U || outEntries == nullptr) return VfsStatus::InvalidPath;

    DirEntryInfo tmp[16]{};
    const std::size_t batch = (maxEntries < 16U) ? maxEntries : 16U;
    const VolumeStatus rc = vol_->listDir(relPath, cursor, tmp, batch, outCount, outNextCursor, outEof);
    if(rc != VolumeStatus::Ok) return mapStatus(rc);
    for(std::size_t i = 0; i < outCount; ++i) {
        std::memcpy(outEntries[i].name, tmp[i].name, sizeof(outEntries[i].name));
        outEntries[i].size = tmp[i].size;
        outEntries[i].isDir = tmp[i].isDir;
        outEntries[i].mtimeUnix = 0U;
    }
    return VfsStatus::Ok;
}

VfsStatus LfsVolumeAdapter::mkdir(const char* relPath)
{
    if(!isOnline()) return VfsStatus::Offline;
    if(!isValidVolumePath(relPath)) return VfsStatus::InvalidPath;
    return mapStatus(vol_->mkdir(relPath));
}

VfsStatus LfsVolumeAdapter::writeAtomic(const char* relPath, const std::uint8_t* data, std::size_t len)
{
    if(!isOnline()) return VfsStatus::Offline;
    if(!isValidVolumePath(relPath)) return VfsStatus::InvalidPath;
    return mapStatus(vol_->writeFileAtomic(relPath, data, len));
}

VfsStatus LfsVolumeAdapter::readRange(const char* relPath, std::uint64_t offset,
                                      std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen)
{
    outLen = 0U;
    if(!isOnline()) return VfsStatus::Offline;
    if(!isValidVolumePath(relPath)) return VfsStatus::InvalidPath;
    return mapStatus(vol_->readFileRange(relPath, offset, outBuf, maxLen, outLen));
}

VfsStatus LfsVolumeAdapter::rename(const char* oldRel, const char* newRel)
{
    if(!isOnline()) return VfsStatus::Offline;
    if(!isValidVolumePath(oldRel) || !isValidVolumePath(newRel)) return VfsStatus::InvalidPath;
    return mapStatus(vol_->rename(oldRel, newRel));
}

VfsStatus LfsVolumeAdapter::remove(const char* relPath)
{
    if(!isOnline()) return VfsStatus::Offline;
    if(!isValidVolumePath(relPath)) return VfsStatus::InvalidPath;
    return mapStatus(vol_->remove(relPath));
}

bool VfsRouter::resolve(const char* fullPath, IVolume*& outVol, bool& outIsSd, char outRel[256]) const
{
    outVol = nullptr;
    outIsSd = false;
    outRel[0] = '\0';
    if(fullPath == nullptr || fullPath[0] == '\0') return false;

    const char* rest = nullptr;
    if(std::strncmp(fullPath, "/int", 4U) == 0 && (fullPath[4] == '/' || fullPath[4] == '\0')) {
        outVol = intVol_;
        outIsSd = false;
        rest = fullPath + 4U;
    }
    else if(std::strncmp(fullPath, "int:", 4U) == 0) {
        outVol = intVol_;
        outIsSd = false;
        rest = fullPath + 4U;
    }
    else if(std::strncmp(fullPath, "/sd", 3U) == 0 && (fullPath[3] == '/' || fullPath[3] == '\0')) {
        outVol = sdVol_;
        outIsSd = true;
        rest = fullPath + 3U;
    }
    else if(std::strncmp(fullPath, "sd:", 3U) == 0) {
        outVol = sdVol_;
        outIsSd = true;
        rest = fullPath + 3U;
    }
    else {
        return false;
    }

    if(rest[0] == '\0') {
        outRel[0] = '/';
        outRel[1] = '\0';
    }
    else if(rest[0] == '/') {
        const std::size_t n = std::strlen(rest);
        if(n >= 256U) return false;
        std::memcpy(outRel, rest, n + 1U);
    }
    else {
        const std::size_t n = std::strlen(rest);
        if(n + 1U >= 256U) return false;
        outRel[0] = '/';
        std::memcpy(outRel + 1U, rest, n + 1U);
    }
    return isValidVolumePath(outRel);
}

VfsStatus VfsRouter::statFs(bool sd, VfsStatFs& out)
{
    IVolume* v = sd ? sdVol_ : intVol_;
    if(v == nullptr) {
        out = {};
        return VfsStatus::Offline;
    }
    return v->statFs(out);
}

VfsStatus VfsRouter::stat(const char* fullPath, VfsFileStat& out)
{
    IVolume* v = nullptr;
    bool isSd = false;
    char rel[256]{};
    if(!resolve(fullPath, v, isSd, rel)) return VfsStatus::InvalidPath;
    if(v == nullptr) return VfsStatus::Offline;
    return v->stat(rel, out);
}

VfsStatus VfsRouter::listDir(const char* fullPath, std::uint32_t cursor,
                             VfsDirEntry* outEntries, std::size_t maxEntries,
                             std::size_t& outCount, std::uint32_t& outNextCursor, bool& outEof)
{
    IVolume* v = nullptr;
    bool isSd = false;
    char rel[256]{};
    if(!resolve(fullPath, v, isSd, rel)) return VfsStatus::InvalidPath;
    if(v == nullptr) return VfsStatus::Offline;
    return v->listDir(rel, cursor, outEntries, maxEntries, outCount, outNextCursor, outEof);
}

VfsStatus VfsRouter::mkdir(const char* fullPath)
{
    IVolume* v = nullptr;
    bool isSd = false;
    char rel[256]{};
    if(!resolve(fullPath, v, isSd, rel)) return VfsStatus::InvalidPath;
    if(v == nullptr) return VfsStatus::Offline;
    return v->mkdir(rel);
}

VfsStatus VfsRouter::writeAtomic(const char* fullPath, const std::uint8_t* data, std::size_t len)
{
    IVolume* v = nullptr;
    bool isSd = false;
    char rel[256]{};
    if(!resolve(fullPath, v, isSd, rel)) return VfsStatus::InvalidPath;
    if(v == nullptr) return VfsStatus::Offline;
    return v->writeAtomic(rel, data, len);
}

VfsStatus VfsRouter::readRange(const char* fullPath, std::uint64_t offset,
                               std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen)
{
    IVolume* v = nullptr;
    bool isSd = false;
    char rel[256]{};
    if(!resolve(fullPath, v, isSd, rel)) return VfsStatus::InvalidPath;
    if(v == nullptr) return VfsStatus::Offline;
    return v->readRange(rel, offset, outBuf, maxLen, outLen);
}

VfsStatus VfsRouter::rename(const char* oldFull, const char* newFull)
{
    IVolume* v1 = nullptr;
    IVolume* v2 = nullptr;
    bool sd1 = false, sd2 = false;
    char rel1[256]{}, rel2[256]{};
    if(!resolve(oldFull, v1, sd1, rel1) || !resolve(newFull, v2, sd2, rel2)) return VfsStatus::InvalidPath;
    if(v1 == nullptr || v2 == nullptr) return VfsStatus::Offline;
    if(v1 != v2) return VfsStatus::InvalidPath; /* Cross-volume move must use copyFile(..., removeSrc=true) */
    return v1->rename(rel1, rel2);
}

VfsStatus VfsRouter::remove(const char* fullPath)
{
    IVolume* v = nullptr;
    bool isSd = false;
    char rel[256]{};
    if(!resolve(fullPath, v, isSd, rel)) return VfsStatus::InvalidPath;
    if(v == nullptr) return VfsStatus::Offline;
    return v->remove(rel);
}

VfsStatus VfsRouter::copyFile(const char* srcFull, const char* dstFull,
                              std::uint8_t* scratchBuf, std::size_t scratchCap,
                              bool removeSrc, bool autoRenameOnConflict,
                              char* outFinalDst, std::size_t outFinalCap)
{
    IVolume* srcVol = nullptr;
    IVolume* dstVol = nullptr;
    bool srcSd = false, dstSd = false;
    char srcRel[256]{}, dstRel[256]{};
    if(scratchBuf == nullptr || scratchCap == 0U) return VfsStatus::InvalidPath;
    if(!resolve(srcFull, srcVol, srcSd, srcRel) || !resolve(dstFull, dstVol, dstSd, dstRel)) {
        return VfsStatus::InvalidPath;
    }
    if(srcVol == nullptr || dstVol == nullptr || !srcVol->isOnline() || !dstVol->isOnline()) {
        return VfsStatus::Offline;
    }

    VfsFileStat st{};
    VfsStatus rc = srcVol->stat(srcRel, st);
    if(rc != VfsStatus::Ok) return rc;
    if(st.isDir) return VfsStatus::InvalidPath;
    if(st.size > scratchCap) return VfsStatus::NoSpace;

    /* Read complete source file into scratch buffer */
    std::size_t readTotal = 0U;
    while(readTotal < st.size) {
        std::size_t chunk = 0U;
        rc = srcVol->readRange(srcRel, readTotal, scratchBuf + readTotal,
                               static_cast<std::size_t>(st.size) - readTotal, chunk);
        if(rc != VfsStatus::Ok) return rc;
        if(chunk == 0U) return VfsStatus::IoError;
        readTotal += chunk;
    }

    /* Check case-insensitive destination collision and auto-append _1, _2... if requested */
    char finalRel[256]{};
    std::memcpy(finalRel, dstRel, std::strlen(dstRel) + 1U);
    if(autoRenameOnConflict) {
        char dir[256]{}, base[256]{};
        if(splitDirAndBase(dstRel, dir, base) && dirHasCaseInsensitiveName(dstVol, dir, base)) {
            const char* dot = std::strrchr(base, '.');
            char stem[200]{};
            const char* ext = (dot != nullptr && dot != base) ? dot : "";
            const std::size_t stemLen = (dot != nullptr && dot != base)
                                            ? static_cast<std::size_t>(dot - base)
                                            : std::strlen(base);
            if(stemLen < sizeof(stem)) {
                std::memcpy(stem, base, stemLen);
                stem[stemLen] = '\0';
                for(int idx = 1; idx <= 99; ++idx) {
                    char candBase[256]{};
                    char numStr[16]{};
                    formatUint(static_cast<std::uint32_t>(idx), numStr);
                    std::size_t cp = 0U;
                    if(appendBuf(candBase, sizeof(candBase), cp, stem) &&
                       appendBuf(candBase, sizeof(candBase), cp, "_") &&
                       appendBuf(candBase, sizeof(candBase), cp, numStr) &&
                       appendBuf(candBase, sizeof(candBase), cp, ext) &&
                       !dirHasCaseInsensitiveName(dstVol, dir, candBase)) {
                        std::size_t fp = 0U;
                        if(std::strcmp(dir, "/") == 0) {
                            (void)appendBuf(finalRel, sizeof(finalRel), fp, "/");
                            (void)appendBuf(finalRel, sizeof(finalRel), fp, candBase);
                        }
                        else {
                            (void)appendBuf(finalRel, sizeof(finalRel), fp, dir);
                            (void)appendBuf(finalRel, sizeof(finalRel), fp, "/");
                            (void)appendBuf(finalRel, sizeof(finalRel), fp, candBase);
                        }
                        break;
                    }
                }
            }
        }
    }

    /* Never overwrite an existing destination on copy/move; propagate any non-NotFound stat error. */
    VfsFileStat dstExisting{};
    const VfsStatus dstStatRc = dstVol->stat(finalRel, dstExisting);
    if(dstStatRc == VfsStatus::Ok) {
        return VfsStatus::AlreadyExists;
    }
    if(dstStatRc != VfsStatus::NotFound) {
        return dstStatRc;
    }

    rc = dstVol->writeAtomic(finalRel, scratchBuf, readTotal);
    if(rc != VfsStatus::Ok) return rc;

    if(removeSrc) {
        const VfsStatus rmRc = srcVol->remove(srcRel);
        if(rmRc != VfsStatus::Ok) {
            /* Roll back newly committed destination copy so a failed move never leaves duplicates! */
            (void)dstVol->remove(finalRel);
            return rmRc;
        }
    }
    if(outFinalDst != nullptr && outFinalCap > 0U) {
        std::size_t dp = 0U;
        outFinalDst[0] = '\0';
        (void)appendBuf(outFinalDst, outFinalCap, dp, dstSd ? "/sd" : "/int");
        (void)appendBuf(outFinalDst, outFinalCap, dp, finalRel);
    }
    return VfsStatus::Ok;
}

VfsStatus VfsRouter::selectSaveRoot(SavePolicy policy, char outRoot[64])
{
    outRoot[0] = '\0';
    if(policy == SavePolicy::InternalOnly) {
        if(intVol_ == nullptr || !intVol_->isOnline()) return VfsStatus::Offline;
        std::memcpy(outRoot, "/int", 5U);
        return VfsStatus::Ok;
    }
    if(policy == SavePolicy::SdOnly) {
        if(sdVol_ == nullptr || !sdVol_->isOnline()) return VfsStatus::Offline;
        VfsStatFs sf{};
        if(sdVol_->statFs(sf) != VfsStatus::Ok || !sf.online || sf.readOnly) return VfsStatus::Offline;
        std::memcpy(outRoot, "/sd/Freescope", 14U);
        return VfsStatus::Ok;
    }
    /* AutoPreferSd */
    if(sdVol_ != nullptr && sdVol_->isOnline()) {
        VfsStatFs sf{};
        if(sdVol_->statFs(sf) == VfsStatus::Ok && sf.online && !sf.readOnly) {
            std::memcpy(outRoot, "/sd/Freescope", 14U);
            return VfsStatus::Ok;
        }
    }
    if(intVol_ != nullptr && intVol_->isOnline()) {
        std::memcpy(outRoot, "/int", 5U);
        return VfsStatus::Ok;
    }
    return VfsStatus::Offline;
}

} // namespace freescope::storage
