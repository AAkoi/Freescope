#pragma once

#include "pc_host/transport.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>

namespace freescope::pc_host {

/* Reserved Stage-3 USB 3.0 transport backend for CH32H417WEU6 (WinUSB / libusb-1.0).
   Defines the endpoint geometry and async Bulk IN multi-URB parameters per
   PC上位机与Web波形端方案.md §2.2 so Stage-3 hardware bring-up drops directly into ITransport. */
class Usb3Transport final : public ITransport {
public:
    static constexpr std::uint16_t kDefaultVendorId = 0x1A86U;
    static constexpr std::uint16_t kDefaultProductId = 0x5537U;
    static constexpr std::uint8_t kBulkInEndpoint = 0x81U;
    static constexpr std::uint8_t kBulkOutEndpoint = 0x01U;
    static constexpr std::size_t kAsyncUrbQueueDepth = 12U;
    static constexpr std::size_t kAsyncUrbBufferBytes = 256U * 1024U;

    explicit Usb3Transport(TransportConfig config);
    ~Usb3Transport() override = default;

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

private:
    TransportConfig config_;
    std::atomic<TransportState> state_{TransportState::Disconnected};
    mutable std::mutex mutex_;
    TransportStats stats_{};
};

} // namespace freescope::pc_host
