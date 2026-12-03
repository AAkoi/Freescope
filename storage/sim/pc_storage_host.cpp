#include "pc_storage_host.hpp"

#include <cstring>
#include <fstream>

namespace freescope::storage::sim {
namespace {

struct FlatRgb565Ctx {
    const std::uint16_t* pixels;
    std::uint32_t width;
};

bool readFlatRgb565Row(void* ctxPtr, std::uint32_t y, std::uint16_t* dst)
{
    const auto* ctx = static_cast<const FlatRgb565Ctx*>(ctxPtr);
    if(ctx == nullptr || ctx->pixels == nullptr) return false;
    std::memcpy(dst, ctx->pixels + static_cast<std::size_t>(y) * ctx->width,
                static_cast<std::size_t>(ctx->width) * sizeof(std::uint16_t));
    return true;
}

bool vecSinkWrite(void* ctxPtr, const std::uint8_t* data, std::size_t len)
{
    auto* vec = static_cast<std::vector<std::uint8_t>*>(ctxPtr);
    if(vec == nullptr) return false;
    vec->insert(vec->end(), data, data + len);
    return true;
}

bool noopSinkWrite(void*, const std::uint8_t*, std::size_t)
{
    return true;
}

} // namespace

bool PcStorageHost::loadFontBytes(const std::filesystem::path& path)
{
    fontTtf_.clear();
    if(path.empty()) return false;
    std::error_code ec;
    if(!std::filesystem::is_regular_file(path, ec)) return false;
    std::ifstream in(path, std::ios::binary);
    if(!in) return false;
    std::vector<std::uint8_t> raw((std::istreambuf_iterator<char>(in)),
                                  std::istreambuf_iterator<char>());
    /* Unwrap 32-byte "FSFN" header produced by build_font_subset.py if present. */
    if(raw.size() > 32U && std::memcmp(raw.data(), "FSFN", 4U) == 0) {
        fontTtf_.assign(raw.begin() + 32, raw.end());
    } else {
        fontTtf_ = std::move(raw);
    }
    return !fontTtf_.empty();
}

bool PcStorageHost::open(const PcStorageConfig& cfg)
{
    close();
    if(!deriveFlashLayout(cfg.flashSizeBytes, layout_)) {
        return false;
    }

    const JedecId jedec = cfg.flashSizeBytes >= 64ULL * 1024ULL * 1024ULL
                              ? JedecId{0xEFU, 0x40U, 0x20U}
                              : JedecId{0xEFU, 0x40U, 0x19U};
    flash_ = std::make_unique<FlashHalSim>(cfg.flashSizeBytes, jedec, cfg.flashImagePath.string());
    flash_->configureDefaultSfdp();

    const PartitionEntry& sysPart = layout_.get(PartitionId::SysFs);
    const PartitionEntry& mediaPart = layout_.get(PartitionId::MediaFs);
    if(sysfs_.mount(flash_.get(), sysPart, true, nullptr) != VolumeStatus::Ok) {
        close();
        return false;
    }
    if(mediafs_.mount(flash_.get(), mediaPart, true, nullptr) != VolumeStatus::Ok) {
        close();
        return false;
    }
    mediafs_.setFreeReservePercent(20U);

    if(cfg.enableSd && !cfg.sdRootDir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(cfg.sdRootDir / "Freescope", ec);
        sdServer_ = std::make_unique<FakeStm32SdServer>(cfg.sdRootDir);
        rpcTxBuf_.assign(16U * 1024U, 0U);
        rpcRxBuf_.assign(16U * 1024U, 0U);
        remoteSd_.init(sdServer_->makeTransport(), rpcTxBuf_.data(), rpcTxBuf_.size(),
                       rpcRxBuf_.data(), rpcRxBuf_.size());
        (void)remoteSd_.handshake();
        service_.init(&sysfs_, &mediafs_, &remoteSd_);
    } else {
        service_.init(&sysfs_, &mediafs_, nullptr);
    }

    if(!cfg.fontPath.empty()) {
        (void)loadFontBytes(cfg.fontPath);
    }
    open_ = true;
    return true;
}

void PcStorageHost::close()
{
    if(mediafs_.mounted()) mediafs_.unmount();
    if(sysfs_.mounted()) sysfs_.unmount();
    if(flash_) (void)flash_->sync();
    sdServer_.reset();
    flash_.reset();
    fontTtf_.clear();
    open_ = false;
}

void PcStorageHost::setSdPresent(bool present)
{
    if(sdServer_) {
        sdServer_->setCardPresent(present);
        (void)remoteSd_.handshake();
    }
}

VfsStatus PcStorageHost::saveScreenshotRgb565(std::uint32_t width, std::uint32_t height,
                                              const std::uint16_t* rgb565,
                                              const char* customBaseUtf8,
                                              std::string* outPath,
                                              std::uint64_t* outBytes)
{
    if(!open_ || rgb565 == nullptr || width == 0U || height == 0U) return VfsStatus::InvalidPath;
    auto ws = std::make_unique<PngEncoderWorkspace>();
    /* Worst-case uncompressed PNG buffer: 2 MiB comfortably covers 2160x1080 oscilloscope shots. */
    std::vector<std::uint8_t> pngBuf(2U * 1024U * 1024U);
    FlatRgb565Ctx rowCtx{rgb565, width};
    Rgb565RowSource src{&rowCtx, &readFlatRgb565Row};
    char saved[256]{};
    const VfsStatus st = service_.saveScreenshotRgb565(
        width, height, src, customBaseUtf8, *ws, pngBuf.data(), pngBuf.size(),
        saved, sizeof(saved), outBytes);
    if(st == VfsStatus::Ok) {
        if(flash_) (void)flash_->sync();
        if(outPath != nullptr) *outPath = saved;
    }
    return st;
}

VfsStatus PcStorageHost::saveReportPdfRgb565(std::uint32_t width, std::uint32_t height,
                                             const std::uint16_t* rgb565,
                                             const PdfReportSpec& specWithoutImage,
                                             const char* customBaseUtf8,
                                             std::string* outPath,
                                             std::uint64_t* outBytes)
{
    if(!open_) return VfsStatus::Offline;
    PdfReportSpec spec = specWithoutImage;
    std::vector<std::uint8_t> zlibImg;
    if(rgb565 != nullptr && width > 0U && height > 0U) {
        auto ws = std::make_unique<PngEncoderWorkspace>();
        FlatRgb565Ctx rowCtx{rgb565, width};
        Rgb565RowSource src{&rowCtx, &readFlatRgb565Row};
        ByteSink discard{nullptr, &noopSinkWrite};
        ByteSink zlibSink{&zlibImg, &vecSinkWrite};
        const PngEncodeResult enc = encodeRgb565ToPng(width, height, src, discard, *ws, &zlibSink);
        if(!enc.ok || zlibImg.empty()) return VfsStatus::IoError;
        spec.imageZlib = zlibImg.data();
        spec.imageZlibLen = zlibImg.size();
        spec.imageWidth = width;
        spec.imageHeight = height;
    }
    std::vector<std::uint8_t> subsetScratch(128U * 1024U);
    std::vector<std::uint8_t> pdfBuf(2U * 1024U * 1024U);
    char saved[256]{};
    const VfsStatus st = service_.saveReportPdf(
        spec,
        fontTtf_.empty() ? nullptr : fontTtf_.data(), fontTtf_.size(),
        subsetScratch.data(), subsetScratch.size(),
        pdfBuf.data(), pdfBuf.size(),
        customBaseUtf8, saved, sizeof(saved), outBytes);
    if(st == VfsStatus::Ok) {
        if(flash_) (void)flash_->sync();
        if(outPath != nullptr) *outPath = saved;
    }
    return st;
}

} // namespace freescope::storage::sim
