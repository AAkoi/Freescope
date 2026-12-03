#pragma once

#include "pc_host/frame_recorder.hpp"
#include "pc_host/wave_protocol.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace freescope::pc_host {

enum class DeviceMode {
    Sim,
    Mock,
    Tcp,
    Usb3,
};

enum class TransportState {
    Disconnected,
    Connecting,
    Connected,
    Reconnecting,
    Unavailable,
    Error,
};

struct TransportConfig {
    DeviceMode mode = DeviceMode::Sim;
    std::string host = "192.168.2.1";
    std::uint16_t ctrlPort = 5025;
    std::uint16_t dataPort = 5026;
    int streamFps = 60;
    int streamDepth = 1024;
    bool crcEnabled = true;
    std::string recordPath;
};

struct TransportStats {
    TransportState state = TransportState::Disconnected;
    std::string modeLabel;
    std::string endpoint;
    std::string deviceIdn;
    std::string lastError;
    double measuredFps = 0.0;
    double measuredMbps = 0.0;
    std::uint64_t rxFrames = 0;
    std::uint64_t rxBytes = 0;
    std::uint64_t droppedFrames = 0;
    std::uint64_t crcErrors = 0;
    std::uint64_t seqGaps = 0;
    std::uint64_t commandsSent = 0;
    std::uint64_t commandErrors = 0;
    RemoteScopeState remoteState{};
    std::uint64_t remoteStateVersion = 0;
    std::uint64_t connectionEpoch = 0;
};

class ITransport {
public:
    virtual ~ITransport() = default;

    virtual bool start() = 0;
    virtual void stop() = 0;
    virtual TransportState state() const = 0;

    /* Enqueue an asynchronous SCPI-lite command (non-blocking, safe for 60 Hz UI thread). */
    virtual void enqueueCommand(std::string command) = 0;

    /* Synchronous SCPI-lite command round-trip (used by tests / explicit queries). */
    virtual bool sendCommandSync(std::string_view command, std::string& response,
                                 int timeoutMs = 1500) = 0;

    /* Pop the newest decoded frame from the lock-free SPSC ring (non-blocking). */
    virtual bool popLatestFrame(DecodedWaveFrame& out, std::uint64_t& skippedForDisplay) = 0;

    /* Update fallback vertical/horizontal scales used when decoding v1 (32 B) frames. */
    virtual void setFallbackScaling(const std::array<double, kMaxWaveChannels>& voltsPerDiv,
                                    double timebaseSecPerDiv, double sampleRateHz) = 0;

    virtual void setRecorder(FrameRecorder* recorder) = 0;
    virtual TransportStats stats() const = 0;
};

std::unique_ptr<ITransport> createTransport(const TransportConfig& config);
const char* deviceModeName(DeviceMode mode);

} // namespace freescope::pc_host
