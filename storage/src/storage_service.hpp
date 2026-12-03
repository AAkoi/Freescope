#pragma once

#include "lfs_volume.hpp"
#include "name_rules.hpp"
#include "pdf_writer.hpp"
#include "png_writer.hpp"
#include "vfs.hpp"

#include <cstddef>
#include <cstdint>

namespace freescope::storage {

/* High-level freestanding storage orchestrator over SYSFS (/settings.bin, /seq.bin),
 * MEDIAFS (/int), and STM32 SD (/sd via RemoteVolume/FSRPC).
 * Zero heap allocations; caller provides fixed scratch buffers for PNG/PDF/copy operations. */
class StorageService {
public:
    static constexpr std::uint32_t kCursorSdPhaseBit = 0x80000000U;

    bool init(LfsVolume* sysfs, LfsVolume* mediafs, IVolume* sdVol = nullptr);
    void setSdVolume(IVolume* sdVol);

    void setSavePolicy(SavePolicy policy) { policy_ = policy; }
    SavePolicy savePolicy() const { return policy_; }
    bool isSdOnline() const;
    VfsRouter& vfs() { return vfs_; }
    const VfsRouter& vfs() const { return vfs_; }

    /* Settings persistence on SYSFS (/settings.bin), atomic .tmp -> rename. */
    std::size_t loadSettings(std::uint8_t* outBuf, std::size_t capacity);
    bool saveSettings(const std::uint8_t* data, std::size_t len);

    /* Persistent monotonic sequence counter on SYSFS (/seq.bin, CRC32-protected). */
    std::uint32_t nextSequence();

    /* Stream RGB565 frame into PNG and store atomically on target volume per SavePolicy.
     * `customBaseNameUtf8` may be nullptr/empty for auto-name `Freescope_NNNN.png`.
     * Writes final canonical VFS path ("int:/..." or "sd:/Freescope/...") into `outSavedPath`. */
    VfsStatus saveScreenshotRgb565(std::uint32_t width, std::uint32_t height,
                                   Rgb565RowSource source,
                                   const char* customBaseNameUtf8,
                                   PngEncoderWorkspace& pngWs,
                                   std::uint8_t* pngBuf, std::size_t pngCap,
                                   char* outSavedPath = nullptr, std::size_t outPathCap = 0,
                                   std::uint64_t* outBytes = nullptr);

    /* Build Chinese PDF 1.4 report (reusing optional raw PNG-Sub zlib stream in `spec`) and
     * store atomically on target volume per SavePolicy. */
    VfsStatus saveReportPdf(const PdfReportSpec& spec,
                            const std::uint8_t* ttfFontData, std::size_t ttfFontLen,
                            std::uint8_t* subsetScratch, std::size_t subsetScratchCap,
                            std::uint8_t* pdfBuf, std::size_t pdfCap,
                            const char* customBaseNameUtf8,
                            char* outSavedPath = nullptr, std::size_t outPathCap = 0,
                            std::uint64_t* outBytes = nullptr);

    /* Unified file list:
     * - When `pathOrEmpty` is nullptr / "" / "/", merges `/int` and `/sd/Freescope` (skipping SD if offline).
     * - Otherwise lists the specified `int:...` / `/int...` or `sd:...` / `/sd...` directory.
     * Returned entry names carry explicit canonical `int:/...` or `sd:/...` prefixes. */
    VfsStatus listUnified(const char* pathOrEmpty, std::uint32_t cursor,
                          VfsDirEntry* outEntries, std::size_t maxEntries,
                          std::size_t& outCount, std::uint32_t& outNextCursor, bool& outEof);

    VfsStatus statFs(bool sd, VfsStatFs& out);
    VfsStatus stat(const char* path, VfsFileStat& out);
    VfsStatus readRange(const char* path, std::uint64_t offset,
                        std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen);
    VfsStatus remove(const char* path);
    VfsStatus copyFile(const char* srcPath, const char* dstPath,
                       std::uint8_t* scratchBuf, std::size_t scratchCap,
                       bool autoRenameOnConflict = true,
                       char* outFinalDst = nullptr, std::size_t outFinalCap = 0);
    VfsStatus moveFile(const char* srcPath, const char* dstPath,
                       std::uint8_t* scratchBuf, std::size_t scratchCap,
                       bool autoRenameOnConflict = false,
                       char* outFinalDst = nullptr, std::size_t outFinalCap = 0);

private:
    bool buildTargetPath(const char* root, const char* customBaseUtf8, const char* ext,
                         char outFullPath[256], char outCanonicalPath[256]);
    static bool formatCanonicalPath(bool isSd, const char* relDir, const char* name,
                                    char outPath[256]);

    LfsVolume* sysfs_ = nullptr;
    LfsVolumeAdapter mediaAdapter_{};
    IVolume* sdVol_ = nullptr;
    VfsRouter vfs_{};
    SavePolicy policy_ = SavePolicy::AutoPreferSd;
    std::uint32_t seqCache_ = 0U;
    bool seqLoaded_ = false;
};

} // namespace freescope::storage
