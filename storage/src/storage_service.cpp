#include "storage_service.hpp"

#include "crc32.hpp"

#include <algorithm>
#include <cstring>

namespace freescope::storage {
namespace {

constexpr std::uint32_t kSeqMagic = 0x53455131U; /* "SEQ1" */
constexpr char kSettingsPath[] = "/settings.bin";
constexpr char kSeqPath[] = "/seq.bin";

void storeLe32(std::uint8_t* p, std::uint32_t v)
{
    p[0] = static_cast<std::uint8_t>(v & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
    p[3] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
}

std::uint32_t loadLe32(const std::uint8_t* p)
{
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) |
           (static_cast<std::uint32_t>(p[3]) << 24U);
}

void copyStr(char* dst, std::size_t cap, const char* src)
{
    if(dst == nullptr || cap == 0U) return;
    if(src == nullptr) {
        dst[0] = '\0';
        return;
    }
    const std::size_t len = std::strlen(src);
    const std::size_t n = len < cap - 1U ? len : cap - 1U;
    if(n > 0U) std::memcpy(dst, src, n);
    dst[n] = '\0';
}

bool appendStr(char* dst, std::size_t cap, const char* src)
{
    if(dst == nullptr || cap == 0U || src == nullptr) return false;
    const std::size_t cur = std::strlen(dst);
    const std::size_t add = std::strlen(src);
    if(cur + add >= cap) return false;
    std::memcpy(dst + cur, src, add + 1U);
    return true;
}

void formatSeqDigits(std::uint32_t seq, char out[16])
{
    char rev[16]{};
    std::size_t n = 0U;
    std::uint32_t v = seq;
    do {
        rev[n++] = static_cast<char>('0' + (v % 10U));
        v /= 10U;
    } while(v != 0U && n < 12U);
    while(n < 4U) rev[n++] = '0';
    for(std::size_t i = 0U; i < n; ++i) {
        out[i] = rev[n - 1U - i];
    }
    out[n] = '\0';
}

bool endsWithCi(const char* str, const char* suffix)
{
    const std::size_t slen = std::strlen(str);
    const std::size_t xlen = std::strlen(suffix);
    if(slen < xlen) return false;
    return equalsCaseInsensitiveAscii(str + (slen - xlen), suffix);
}

struct BufferSinkCtx {
    std::uint8_t* buf = nullptr;
    std::size_t cap = 0U;
    std::size_t used = 0U;
    bool overflow = false;
};

bool writeToBufferSink(void* ctxPtr, const std::uint8_t* data, std::size_t len)
{
    auto* ctx = static_cast<BufferSinkCtx*>(ctxPtr);
    if(ctx == nullptr || ctx->overflow) return false;
    if(len > ctx->cap - ctx->used) {
        ctx->overflow = true;
        return false;
    }
    if(len > 0U) {
        std::memcpy(ctx->buf + ctx->used, data, len);
        ctx->used += len;
    }
    return true;
}

} // namespace

bool StorageService::init(LfsVolume* sysfs, LfsVolume* mediafs, IVolume* sdVol)
{
    sysfs_ = sysfs;
    mediaAdapter_.bind(mediafs);
    sdVol_ = sdVol;
    vfs_.mountInternal(mediafs != nullptr ? &mediaAdapter_ : nullptr);
    vfs_.mountSd(sdVol_);
    seqCache_ = 0U;
    seqLoaded_ = false;
    return mediafs != nullptr;
}

void StorageService::setSdVolume(IVolume* sdVol)
{
    sdVol_ = sdVol;
    vfs_.mountSd(sdVol_);
}

bool StorageService::isSdOnline() const
{
    return sdVol_ != nullptr && sdVol_->isOnline();
}

std::size_t StorageService::loadSettings(std::uint8_t* outBuf, std::size_t capacity)
{
    if(sysfs_ == nullptr || !sysfs_->mounted() || outBuf == nullptr || capacity == 0U) {
        return 0U;
    }
    std::size_t readLen = 0U;
    const VolumeStatus st = sysfs_->readFile(kSettingsPath, outBuf, capacity, readLen);
    return st == VolumeStatus::Ok ? readLen : 0U;
}

bool StorageService::saveSettings(const std::uint8_t* data, std::size_t len)
{
    if(sysfs_ == nullptr || !sysfs_->mounted() || data == nullptr || len == 0U) {
        return false;
    }
    return sysfs_->writeFileAtomic(kSettingsPath, data, len) == VolumeStatus::Ok;
}

std::uint32_t StorageService::nextSequence()
{
    if(!seqLoaded_ && sysfs_ != nullptr && sysfs_->mounted()) {
        std::uint8_t raw[12]{};
        std::size_t got = 0U;
        if(sysfs_->readFile(kSeqPath, raw, sizeof(raw), got) == VolumeStatus::Ok && got == sizeof(raw)) {
            const std::uint32_t magic = loadLe32(raw);
            const std::uint32_t val = loadLe32(raw + 4U);
            const std::uint32_t crc = loadLe32(raw + 8U);
            if(magic == kSeqMagic && crc == crc32Compute(raw, 8U)) {
                seqCache_ = val;
            }
        }
        seqLoaded_ = true;
    }
    ++seqCache_;
    if(seqCache_ == 0U) seqCache_ = 1U;
    if(sysfs_ != nullptr && sysfs_->mounted()) {
        std::uint8_t raw[12]{};
        storeLe32(raw, kSeqMagic);
        storeLe32(raw + 4U, seqCache_);
        storeLe32(raw + 8U, crc32Compute(raw, 8U));
        (void)sysfs_->writeFileAtomic(kSeqPath, raw, sizeof(raw));
    }
    return seqCache_;
}

bool StorageService::formatCanonicalPath(bool isSd, const char* relDir, const char* name,
                                         char outPath[256])
{
    copyStr(outPath, 256U, isSd ? "sd:" : "int:");
    if(relDir != nullptr && relDir[0] != '\0' && std::strcmp(relDir, "/") != 0) {
        if(relDir[0] != '/' && !appendStr(outPath, 256U, "/")) return false;
        if(!appendStr(outPath, 256U, relDir)) return false;
    }
    const std::size_t curLen = std::strlen(outPath);
    if(curLen == 0U || outPath[curLen - 1U] != '/') {
        if(!appendStr(outPath, 256U, "/")) return false;
    }
    if(name != nullptr && name[0] != '\0') {
        const char* trimmed = name[0] == '/' ? name + 1 : name;
        if(!appendStr(outPath, 256U, trimmed)) return false;
    }
    return true;
}

bool StorageService::buildTargetPath(const char* root, const char* customBaseUtf8, const char* ext,
                                     char outFullPath[256], char outCanonicalPath[256])
{
    const bool isSd = std::strncmp(root, "/sd", 3U) == 0;
    char fileName[200]{};
    if(customBaseUtf8 != nullptr && customBaseUtf8[0] != '\0') {
        char sanitized[180]{};
        if(!sanitizeFileName(customBaseUtf8, sanitized, sizeof(sanitized))) {
            return false;
        }
        copyStr(fileName, sizeof(fileName), sanitized);
        if(!endsWithCi(fileName, ext)) {
            if(!appendStr(fileName, sizeof(fileName), ext)) return false;
        }
    } else {
        char digits[16]{};
        formatSeqDigits(nextSequence(), digits);
        copyStr(fileName, sizeof(fileName), "Freescope_");
        if(!appendStr(fileName, sizeof(fileName), digits) ||
           !appendStr(fileName, sizeof(fileName), ext)) {
            return false;
        }
    }
    if(!isValidFileName(fileName)) return false;

    copyStr(outFullPath, 256U, root);
    if(!appendStr(outFullPath, 256U, "/") || !appendStr(outFullPath, 256U, fileName)) {
        return false;
    }
    const char* relDir = isSd ? "/Freescope" : "/";
    return formatCanonicalPath(isSd, relDir, fileName, outCanonicalPath);
}

VfsStatus StorageService::saveScreenshotRgb565(std::uint32_t width, std::uint32_t height,
                                               Rgb565RowSource source,
                                               const char* customBaseNameUtf8,
                                               PngEncoderWorkspace& pngWs,
                                               std::uint8_t* pngBuf, std::size_t pngCap,
                                               char* outSavedPath, std::size_t outPathCap,
                                               std::uint64_t* outBytes)
{
    if(pngBuf == nullptr || pngCap == 0U || width == 0U || height == 0U) {
        return VfsStatus::InvalidPath;
    }
    char root[64]{};
    const VfsStatus rootSt = vfs_.selectSaveRoot(policy_, root);
    if(rootSt != VfsStatus::Ok) return rootSt;

    BufferSinkCtx sinkCtx{pngBuf, pngCap, 0U, false};
    ByteSink pngSink{&sinkCtx, &writeToBufferSink};
    const PngEncodeResult enc = encodeRgb565ToPng(width, height, source, pngSink, pngWs, nullptr);
    if(!enc.ok || sinkCtx.overflow || sinkCtx.used == 0U) {
        return VfsStatus::NoSpace;
    }

    char fullPath[256]{};
    char canonical[256]{};
    if(!buildTargetPath(root, customBaseNameUtf8, ".png", fullPath, canonical)) {
        return VfsStatus::InvalidPath;
    }
    if(std::strncmp(root, "/sd", 3U) == 0) {
        (void)vfs_.mkdir(root);
    }
    const VfsStatus wrSt = vfs_.writeAtomic(fullPath, pngBuf, sinkCtx.used);
    if(wrSt != VfsStatus::Ok) return wrSt;
    if(outSavedPath != nullptr && outPathCap > 0U) {
        copyStr(outSavedPath, outPathCap, canonical);
    }
    if(outBytes != nullptr) *outBytes = sinkCtx.used;
    return VfsStatus::Ok;
}

VfsStatus StorageService::saveReportPdf(const PdfReportSpec& spec,
                                        const std::uint8_t* ttfFontData, std::size_t ttfFontLen,
                                        std::uint8_t* subsetScratch, std::size_t subsetScratchCap,
                                        std::uint8_t* pdfBuf, std::size_t pdfCap,
                                        const char* customBaseNameUtf8,
                                        char* outSavedPath, std::size_t outPathCap,
                                        std::uint64_t* outBytes)
{
    if(pdfBuf == nullptr || pdfCap == 0U) return VfsStatus::InvalidPath;
    char root[64]{};
    const VfsStatus rootSt = vfs_.selectSaveRoot(policy_, root);
    if(rootSt != VfsStatus::Ok) return rootSt;

    BufferSinkCtx sinkCtx{pdfBuf, pdfCap, 0U, false};
    ByteSink pdfSink{&sinkCtx, &writeToBufferSink};
    const PdfWriteResult res = writeChinesePdfReport(spec, ttfFontData, ttfFontLen,
                                                     subsetScratch, subsetScratchCap, pdfSink);
    if(!res.ok || sinkCtx.overflow || sinkCtx.used == 0U) {
        return VfsStatus::NoSpace;
    }

    char fullPath[256]{};
    char canonical[256]{};
    if(!buildTargetPath(root, customBaseNameUtf8, ".pdf", fullPath, canonical)) {
        return VfsStatus::InvalidPath;
    }
    if(std::strncmp(root, "/sd", 3U) == 0) {
        (void)vfs_.mkdir(root);
    }
    const VfsStatus wrSt = vfs_.writeAtomic(fullPath, pdfBuf, sinkCtx.used);
    if(wrSt != VfsStatus::Ok) return wrSt;
    if(outSavedPath != nullptr && outPathCap > 0U) {
        copyStr(outSavedPath, outPathCap, canonical);
    }
    if(outBytes != nullptr) *outBytes = sinkCtx.used;
    return VfsStatus::Ok;
}

VfsStatus StorageService::listUnified(const char* pathOrEmpty, std::uint32_t cursor,
                                      VfsDirEntry* outEntries, std::size_t maxEntries,
                                      std::size_t& outCount, std::uint32_t& outNextCursor, bool& outEof)
{
    outCount = 0U;
    outNextCursor = 0U;
    outEof = true;
    if(outEntries == nullptr || maxEntries == 0U) return VfsStatus::InvalidPath;

    const bool mergedRoot = (pathOrEmpty == nullptr || pathOrEmpty[0] == '\0' ||
                             std::strcmp(pathOrEmpty, "/") == 0);
    if(!mergedRoot) {
        IVolume* vol = nullptr;
        bool isSd = false;
        char rel[256]{};
        if(!vfs_.resolve(pathOrEmpty, vol, isSd, rel)) return VfsStatus::InvalidPath;
        const VfsStatus st = vfs_.listDir(pathOrEmpty, cursor, outEntries, maxEntries,
                                          outCount, outNextCursor, outEof);
        if(st != VfsStatus::Ok) return st;
        std::size_t kept = 0U;
        for(std::size_t i = 0U; i < outCount; ++i) {
            char orig[256]{};
            copyStr(orig, sizeof(orig), outEntries[i].name);
            if(formatCanonicalPath(isSd, rel, orig, outEntries[kept].name)) {
                if(kept != i) {
                    outEntries[kept].size = outEntries[i].size;
                    outEntries[kept].isDir = outEntries[i].isDir;
                }
                ++kept;
            }
        }
        outCount = kept;
        return VfsStatus::Ok;
    }

    if((cursor & kCursorSdPhaseBit) == 0U) {
        std::size_t intCount = 0U;
        std::uint32_t intNext = 0U;
        bool intEof = true;
        const VfsStatus intSt = vfs_.listDir("/int", cursor, outEntries, maxEntries,
                                             intCount, intNext, intEof);
        if(intSt != VfsStatus::Ok) return intSt;
        std::size_t intKept = 0U;
        for(std::size_t i = 0U; i < intCount; ++i) {
            char orig[256]{};
            copyStr(orig, sizeof(orig), outEntries[i].name);
            if(formatCanonicalPath(false, "/", orig, outEntries[intKept].name)) {
                if(intKept != i) {
                    outEntries[intKept].size = outEntries[i].size;
                    outEntries[intKept].isDir = outEntries[i].isDir;
                }
                ++intKept;
            }
        }
        outCount = intKept;
        if(!intEof) {
            outNextCursor = intNext;
            outEof = false;
            return VfsStatus::Ok;
        }
        if(!isSdOnline()) {
            outNextCursor = 0U;
            outEof = true;
            return VfsStatus::Ok;
        }
        if(outCount >= maxEntries) {
            outNextCursor = kCursorSdPhaseBit;
            outEof = false;
            return VfsStatus::Ok;
        }
        std::size_t sdCount = 0U;
        std::uint32_t sdNext = 0U;
        bool sdEof = true;
        const VfsStatus sdSt = vfs_.listDir("/sd/Freescope", 0U,
                                            outEntries + outCount, maxEntries - outCount,
                                            sdCount, sdNext, sdEof);
        if(sdSt == VfsStatus::Ok) {
            std::size_t sdKept = 0U;
            for(std::size_t i = 0U; i < sdCount; ++i) {
                char orig[256]{};
                copyStr(orig, sizeof(orig), outEntries[outCount + i].name);
                if(formatCanonicalPath(true, "/Freescope", orig, outEntries[outCount + sdKept].name)) {
                    if(sdKept != i) {
                        outEntries[outCount + sdKept].size = outEntries[outCount + i].size;
                        outEntries[outCount + sdKept].isDir = outEntries[outCount + i].isDir;
                    }
                    ++sdKept;
                }
            }
            outCount += sdKept;
            outEof = sdEof;
            outNextCursor = sdEof ? 0U : (kCursorSdPhaseBit | (sdNext & ~kCursorSdPhaseBit));
        } else {
            /* SD went offline or /sd/Freescope doesn't exist yet: internal results remain valid. */
            outNextCursor = 0U;
            outEof = true;
        }
        return VfsStatus::Ok;
    }

    if(!isSdOnline()) {
        outCount = 0U;
        outNextCursor = 0U;
        outEof = true;
        return VfsStatus::Ok;
    }
    const std::uint32_t sdCursor = cursor & ~kCursorSdPhaseBit;
    std::size_t sdCount = 0U;
    std::uint32_t sdNext = 0U;
    bool sdEof = true;
    const VfsStatus sdSt = vfs_.listDir("/sd/Freescope", sdCursor, outEntries, maxEntries,
                                        sdCount, sdNext, sdEof);
    if(sdSt == VfsStatus::NotFound || sdSt == VfsStatus::Offline) {
        outCount = 0U;
        outNextCursor = 0U;
        outEof = true;
        return VfsStatus::Ok;
    }
    if(sdSt != VfsStatus::Ok) return sdSt;
    std::size_t sdKept = 0U;
    for(std::size_t i = 0U; i < sdCount; ++i) {
        char orig[256]{};
        copyStr(orig, sizeof(orig), outEntries[i].name);
        if(formatCanonicalPath(true, "/Freescope", orig, outEntries[sdKept].name)) {
            if(sdKept != i) {
                outEntries[sdKept].size = outEntries[i].size;
                outEntries[sdKept].isDir = outEntries[i].isDir;
            }
            ++sdKept;
        }
    }
    outCount = sdKept;
    outEof = sdEof;
    outNextCursor = sdEof ? 0U : (kCursorSdPhaseBit | (sdNext & ~kCursorSdPhaseBit));
    return VfsStatus::Ok;
}

VfsStatus StorageService::statFs(bool sd, VfsStatFs& out) { return vfs_.statFs(sd, out); }
VfsStatus StorageService::stat(const char* path, VfsFileStat& out) { return vfs_.stat(path, out); }
VfsStatus StorageService::readRange(const char* path, std::uint64_t offset,
                                    std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen)
{
    return vfs_.readRange(path, offset, outBuf, maxLen, outLen);
}
VfsStatus StorageService::remove(const char* path) { return vfs_.remove(path); }

VfsStatus StorageService::copyFile(const char* srcPath, const char* dstPath,
                                   std::uint8_t* scratchBuf, std::size_t scratchCap,
                                   bool autoRenameOnConflict,
                                   char* outFinalDst, std::size_t outFinalCap)
{
    return vfs_.copyFile(srcPath, dstPath, scratchBuf, scratchCap, false,
                         autoRenameOnConflict, outFinalDst, outFinalCap);
}

VfsStatus StorageService::moveFile(const char* srcPath, const char* dstPath,
                                   std::uint8_t* scratchBuf, std::size_t scratchCap,
                                   bool autoRenameOnConflict,
                                   char* outFinalDst, std::size_t outFinalCap)
{
    return vfs_.copyFile(srcPath, dstPath, scratchBuf, scratchCap, true,
                         autoRenameOnConflict, outFinalDst, outFinalCap);
}

} // namespace freescope::storage
