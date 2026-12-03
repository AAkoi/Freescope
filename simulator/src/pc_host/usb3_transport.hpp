#pragma once

#include "pc_host/spsc_ring.hpp"
#include "pc_host/transport.hpp"
#include "pc_host/usb3_virtual_device.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace freescope::pc_host {

/* USB 3.0 transport backend for CH32H417WEU6 (WinUSB / libusb-1.0 abstraction + virtual CH32 device).
 * Preserves reserved Unavailable behavior when no physical hardware and no virtual backend are attached.
 * Activates async multi-URB Bulk streaming, v3 TLV parsing, hot-plug recovery, .fsw recording, and
 * 10 Mpts resumable deep export when `config.host == "virtual://ch32-v3"` or `attachBackend()` is set. */
class Usb3Transport final : public ITransport {
public:
    static constexpr std::uint16_t kDefaultVendorId = 0x1A86U;
    static constexpr std::uint16_t kDefaultProductId = 0x5537U;
    static constexpr std::uint8_t kBulkInEndpoint = 0x81U;
    static constexpr std::uint8_t kBulkOutEndpoint = 0x01U;
    static constexpr std::size_t kAsyncUrbQueueDepth = 12U;
    static constexpr std::size_t kAsyncUrbBufferBytes = 256U * 1024U;

    explicit Usb3Transport(TransportConfig config,
                           std::shared_ptr<IUsb3BulkBackend> backend = nullptr);
    ~Usb3Transport() override;

    void attachBackend(std::shared_ptr<IUsb3BulkBackend> backend);

    bool start() override;
    void stop() override;
    TransportState state() const override;

    void enqueueCommand(std::string command) override;
    bool sendCommandSync(std::string_view command, std::string& response,
                         int timeoutMs = 1500) override;
    bool popLatestFrame(DecodedWaveFrame& out, std::uint64_t& skippedForDisplay) override;
    void setFallbackScaling(const std::array<double, kMaxWaveChannels>& voltsPerDiv,
                            double timebaseSecPerDiv, double sampleRateHz) override;
    void setRecorder(FrameRecorder* recorder) override;
    TransportStats stats() const override;

    /* Run resumable FSDX deep memory export (10 Mpts capable) over active USB3 backend. */
    DeepExportResult exportDeepMemory(const DeepExportRequest& req,
                                      DeepExportResult* resumeFrom = nullptr,
                                      const std::string& outBinPath = {},
                                      const std::string& outCsvPath = {},
                                      std::uint32_t maxCsvRows = 1024U,
                                      const std::atomic<bool>* cancelFlag = nullptr);
    bool isVirtualBackend() const;
    bool setVirtualAttached(bool attached);

private:
    std::shared_ptr<IUsb3BulkBackend> snapshotBackend() const;
    void workerLoop(std::shared_ptr<IUsb3BulkBackend> backend);

    TransportConfig config_;
    std::shared_ptr<IUsb3BulkBackend> backend_;
    std::atomic<TransportState> state_{TransportState::Disconnected};
    std::atomic<bool> stopRequested_{false};
    std::thread worker_;

    SpscRing<DecodedWaveFrame, 8> frameRing_;
    mutable std::mutex mutex_;
    TransportStats stats_{};
    std::array<double, kMaxWaveChannels> fallbackVoltsPerDiv_{{0.2, 0.2, 0.2, 0.2}};
    double fallbackTimebaseSecPerDiv_ = 1e-6;
    double fallbackSampleRateHz_ = 250e6;
    FrameRecorder* recorder_ = nullptr;
};

} // namespace freescope::pc_host
