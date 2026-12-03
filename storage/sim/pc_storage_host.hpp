#pragma once

#include "fake_stm32_sd.hpp"
#include "flash_hal_sim.hpp"
#include "flash_layout.hpp"
#include "lfs_volume.hpp"
#include "remote_volume.hpp"
#include "storage_service.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace freescope::storage::sim {

struct PcStorageConfig {
    std::uint64_t flashSizeBytes = 32ULL * 1024ULL * 1024ULL; /* 32 MiB or 64 MiB */
    std::filesystem::path flashImagePath = "freescope-flash.img";
    std::filesystem::path sdRootDir = "freescope-sd";
    std::filesystem::path fontPath{}; /* Optional TTF or FSFN font blob for Chinese PDF */
    bool enableSd = true;
};

/* Host-side convenience bundle that mounts FlashHalSim (32/64 MiB) + SYSFS + MEDIAFS +
 * FakeStm32SdServer + RemoteVolume + StorageService for the PC simulator and host tests. */
class PcStorageHost {
public:
    bool open(const PcStorageConfig& cfg);
    void close();

    bool isOpen() const { return open_; }
    std::uint64_t flashSizeBytes() const { return flash_ ? flash_->sizeBytes() : 0U; }
    const FlashLayout& layout() const { return layout_; }
    StorageService& service() { return service_; }
    const StorageService& service() const { return service_; }
    FakeStm32SdServer* sdServer() { return sdServer_.get(); }
    LfsVolume& sysfs() { return sysfs_; }
    LfsVolume& mediafs() { return mediafs_; }

    void setSdPresent(bool present);
    const std::vector<std::uint8_t>& fontTtfBytes() const { return fontTtf_; }

    /* Helper: encode RGB565 frame into PNG and store via StorageService. */
    VfsStatus saveScreenshotRgb565(std::uint32_t width, std::uint32_t height,
                                   const std::uint16_t* rgb565,
                                   const char* customBaseUtf8,
                                   std::string* outPath = nullptr,
                                   std::uint64_t* outBytes = nullptr);

    /* Helper: encode RGB565 frame + metadata into Chinese PDF 1.4 and store via StorageService. */
    VfsStatus saveReportPdfRgb565(std::uint32_t width, std::uint32_t height,
                                  const std::uint16_t* rgb565,
                                  const PdfReportSpec& specWithoutImage,
                                  const char* customBaseUtf8,
                                  std::string* outPath = nullptr,
                                  std::uint64_t* outBytes = nullptr);

private:
    bool loadFontBytes(const std::filesystem::path& path);

    bool open_ = false;
    FlashLayout layout_{};
    std::unique_ptr<FlashHalSim> flash_;
    LfsVolume sysfs_{};
    LfsVolume mediafs_{};
    std::unique_ptr<FakeStm32SdServer> sdServer_;
    std::vector<std::uint8_t> rpcTxBuf_;
    std::vector<std::uint8_t> rpcRxBuf_;
    RemoteVolume remoteSd_{};
    StorageService service_{};
    std::vector<std::uint8_t> fontTtf_;
};

} // namespace freescope::storage::sim
