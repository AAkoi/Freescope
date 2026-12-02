#pragma once

#include "pc_host/spsc_ring.hpp"
#include "pc_host/transport.hpp"

#include <atomic>
#include <mutex>
#include <thread>

namespace freescope::pc_host {

/* Offline Mock USB 3.0 / N2 transport for full-stack testing without hardware.
   Produces real v2 (96-byte header) binary frames with IEEE CRC32 on a background thread
   and responds to the full Zynq N2 SCPI-lite command set. */
class MockUsbTransport final : public ITransport {
public:
    explicit MockUsbTransport(TransportConfig config);
    ~MockUsbTransport() override;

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
    void producerLoop();
    std::string handleCommandLocked(std::string_view command);
    std::string formatStateJsonLocked() const;

    TransportConfig config_;
    SpscRing<DecodedWaveFrame, 8> ring_;

    std::atomic<bool> stopRequested_{false};
    std::atomic<TransportState> state_{TransportState::Disconnected};
    std::atomic<FrameRecorder*> recorder_{nullptr};
    std::thread worker_;

    mutable std::mutex mutex_;
    RemoteScopeState deviceState_{};
    bool streaming_ = true;
    int streamFps_ = 60;
    std::uint32_t seq_ = 0;
    TransportStats stats_{};
};

} // namespace freescope::pc_host
