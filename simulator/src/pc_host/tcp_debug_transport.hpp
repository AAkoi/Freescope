#pragma once

#include "pc_host/spsc_ring.hpp"
#include "pc_host/transport.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace freescope::pc_host {

/* Direct TCP transport for Zynq N1/N2 (SCPI-lite control on :5025, binary v1/v2 stream on :5026).
   Uses dedicated control & data I/O threads with lock-free SPSC handoff so the 60 Hz UI never stalls. */
class TcpDebugTransport final : public ITransport {
public:
    explicit TcpDebugTransport(TransportConfig config);
    ~TcpDebugTransport() override;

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
    struct PendingSyncCommand {
        std::string command;
        std::string response;
        bool done = false;
        bool ok = false;
    };

    void controlLoop();
    void dataLoop();
    bool connectControlSocket(std::intptr_t& sockOut);
    bool connectDataSocket(std::intptr_t& sockOut);
    bool exchangeLine(std::intptr_t sock, std::string_view cmd, std::string& response, int timeoutMs);
    bool recvExact(std::intptr_t sock, std::uint8_t* dst, std::size_t len);
    bool syncMagic(std::intptr_t sock, std::uint8_t headerOut[4]);
    void closeControlAndData();
    bool updateRemoteStateFromJson(std::string_view jsonText, std::intptr_t ctrlSock);

    TransportConfig config_;
    SpscRing<DecodedWaveFrame, 8> ring_;

    std::atomic<bool> stopRequested_{false};
    std::atomic<TransportState> state_{TransportState::Disconnected};
    std::atomic<bool> streamReady_{false};
    std::atomic<std::uint64_t> connectionEpoch_{0};
    std::atomic<FrameRecorder*> recorder_{nullptr};

    std::thread ctrlThread_;
    std::thread dataThread_;

    mutable std::mutex cmdMutex_;
    std::condition_variable cmdCv_;
    std::deque<std::string> asyncCommands_;
    std::deque<std::shared_ptr<PendingSyncCommand>> syncCommands_;

    mutable std::mutex scaleMutex_;
    std::array<double, kMaxWaveChannels> fallbackVoltsPerDiv_{{0.2, 0.2, 0.2, 0.2}};
    double fallbackTimebaseSec_ = 1e-6;
    double fallbackSampleRateHz_ = 100.0e6;

    mutable std::mutex statsMutex_;
    TransportStats stats_{};
    std::uint32_t cachedRefGen_ = 0;
    RemoteRefData cachedRefData_{};

    std::mutex sockMutex_;
    std::intptr_t ctrlSock_ = -1;
    std::intptr_t dataSock_ = -1;
};

} // namespace freescope::pc_host
