#include "pc_host/usb3_transport.hpp"
#include "pc_host/mock_usb_transport.hpp"
#include "pc_host/tcp_debug_transport.hpp"

#include <chrono>
#include <cstdio>
#include <vector>

namespace freescope::pc_host {

Usb3Transport::Usb3Transport(TransportConfig config, std::shared_ptr<IUsb3BulkBackend> backend)
    : config_(std::move(config))
    , backend_(std::move(backend))
{
    if(backend_ == nullptr && config_.host == "virtual://ch32-v3") {
        backend_ = std::make_shared<VirtualCh32Device>(config_.streamFps, config_.streamDepth,
                                                       config_.crcEnabled);
    }
    char ep[64]{};
    std::snprintf(ep, sizeof(ep), "usb3://%04X:%04X (EP 0x%02X/0x%02X)",
                  kDefaultVendorId, kDefaultProductId, kBulkInEndpoint, kBulkOutEndpoint);
    stats_.modeLabel = "USB3";
    stats_.endpoint = (backend_ != nullptr) ? backend_->endpointDescription() : std::string(ep);
    if(backend_ == nullptr) {
        stats_.lastError = "USB 3.0 (CH32H417WEU6) backend reserved — pending Stage-3 hardware/WinUSB";
    }
}

Usb3Transport::~Usb3Transport()
{
    stop();
}

std::shared_ptr<IUsb3BulkBackend> Usb3Transport::snapshotBackend() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return backend_;
}

void Usb3Transport::attachBackend(std::shared_ptr<IUsb3BulkBackend> backend)
{
    stop();
    std::lock_guard<std::mutex> lock(mutex_);
    backend_ = std::move(backend);
    if(backend_ != nullptr) {
        stats_.endpoint = backend_->endpointDescription();
        stats_.lastError.clear();
    }
}

bool Usb3Transport::start()
{
    stop();
    auto be = snapshotBackend();
    if(be == nullptr) {
        state_.store(TransportState::Unavailable, std::memory_order_release);
        std::lock_guard<std::mutex> lock(mutex_);
        stats_.state = TransportState::Unavailable;
        stats_.lastError = "USB 3.0 (CH32H417WEU6) backend reserved — pending Stage-3 hardware/WinUSB";
        return false;
    }

    if(!be->open()) {
        state_.store(TransportState::Reconnecting, std::memory_order_release);
        std::lock_guard<std::mutex> lock(mutex_);
        stats_.state = TransportState::Reconnecting;
        stats_.lastError = "USB3 device not attached";
        return false;
    }

    {
        std::string idn;
        std::string stateJson;
        RemoteScopeState rs{};
        (void)be->controlRoundTrip("*IDN?", idn);
        if(be->controlRoundTrip("STATE?", stateJson)) {
            (void)parseStateJson(stateJson, rs);
        }
        std::lock_guard<std::mutex> lock(mutex_);
        stats_.deviceIdn = idn;
        stats_.remoteState = rs;
        stats_.remoteStateVersion = 1;
        stats_.lastError.clear();
        stats_.state = TransportState::Connected;
    }

    stopRequested_.store(false, std::memory_order_release);
    state_.store(TransportState::Connected, std::memory_order_release);
    worker_ = std::thread(&Usb3Transport::workerLoop, this, std::move(be));
    return true;
}

void Usb3Transport::stop()
{
    stopRequested_.store(true, std::memory_order_release);
    if(worker_.joinable()) {
        worker_.join();
    }
    auto be = snapshotBackend();
    if(be != nullptr) {
        be->close();
    }
    state_.store(TransportState::Disconnected, std::memory_order_release);
    std::lock_guard<std::mutex> lock(mutex_);
    stats_.state = TransportState::Disconnected;
}

TransportState Usb3Transport::state() const
{
    return state_.load(std::memory_order_acquire);
}

void Usb3Transport::enqueueCommand(std::string command)
{
    std::string dummy;
    (void)sendCommandSync(command, dummy, 500);
}

bool Usb3Transport::sendCommandSync(std::string_view command, std::string& response, int)
{
    auto be = snapshotBackend();
    if(be == nullptr || state_.load(std::memory_order_acquire) != TransportState::Connected) {
        response = (be == nullptr) ? "ERR USB3_RESERVED" : "ERR USB3_DISCONNECTED";
        std::lock_guard<std::mutex> lock(mutex_);
        ++stats_.commandErrors;
        return false;
    }
    const bool ok = be->controlRoundTrip(command, response);
    std::lock_guard<std::mutex> lock(mutex_);
    ++stats_.commandsSent;
    if(!ok) ++stats_.commandErrors;
    return ok;
}

bool Usb3Transport::popLatestFrame(DecodedWaveFrame& out, std::uint64_t& skippedForDisplay)
{
    return frameRing_.popLatest(out, skippedForDisplay);
}

void Usb3Transport::setFallbackScaling(const std::array<double, kMaxWaveChannels>& voltsPerDiv,
                                       double timebaseSecPerDiv, double sampleRateHz)
{
    std::lock_guard<std::mutex> lock(mutex_);
    fallbackVoltsPerDiv_ = voltsPerDiv;
    fallbackTimebaseSecPerDiv_ = timebaseSecPerDiv;
    fallbackSampleRateHz_ = sampleRateHz;
}

void Usb3Transport::setRecorder(FrameRecorder* recorder)
{
    std::lock_guard<std::mutex> lock(mutex_);
    recorder_ = recorder;
}

TransportStats Usb3Transport::stats() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    TransportStats copy = stats_;
    copy.state = state_.load(std::memory_order_acquire);
    return copy;
}

DeepExportResult Usb3Transport::exportDeepMemory(const DeepExportRequest& req,
                                                 DeepExportResult* resumeFrom,
                                                 const std::string& outBinPath,
                                                 const std::string& outCsvPath,
                                                 std::uint32_t maxCsvRows,
                                                 const std::atomic<bool>* cancelFlag)
{
    auto be = snapshotBackend();
    if(be == nullptr) {
        return DeepExportResult{};
    }
    return runResumableDeepExport(*be, req, resumeFrom, outBinPath, outCsvPath, maxCsvRows, cancelFlag);
}

bool Usb3Transport::isVirtualBackend() const
{
    auto be = snapshotBackend();
    return be != nullptr && be->isVirtualSimulation();
}

bool Usb3Transport::setVirtualAttached(bool attached)
{
    auto be = snapshotBackend();
    return be != nullptr && be->setVirtualAttached(attached);
}

void Usb3Transport::workerLoop(std::shared_ptr<IUsb3BulkBackend> be)
{
    if(be == nullptr) return;
    std::vector<std::uint8_t> urbBuf(kAsyncUrbBufferBytes);
    auto decoded = std::make_unique<DecodedWaveFrame>();
    bool hasPrevSeq = false;
    std::uint32_t prevSeq = 0;
    auto windowStart = std::chrono::steady_clock::now();
    std::uint64_t windowFrames = 0;
    std::uint64_t windowBytes = 0;

    while(!stopRequested_.load(std::memory_order_acquire)) {
        if(!be->isAttached()) {
            state_.store(TransportState::Reconnecting, std::memory_order_release);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stats_.state = TransportState::Reconnecting;
                stats_.lastError = "USB3 hot-unplug detected; waiting for re-attach";
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            continue;
        }
        if(state_.load(std::memory_order_acquire) == TransportState::Reconnecting) {
            if(be->open()) {
                hasPrevSeq = false;
                state_.store(TransportState::Connected, std::memory_order_release);
                std::lock_guard<std::mutex> lock(mutex_);
                stats_.state = TransportState::Connected;
                stats_.lastError.clear();
            }
            else {
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                continue;
            }
        }

        std::size_t rxLen = 0;
        const Usb3BulkStatus st = be->bulkInFrame(urbBuf.data(), urbBuf.size(), rxLen, 50);
        if(st == Usb3BulkStatus::DeviceRemoved) {
            state_.store(TransportState::Reconnecting, std::memory_order_release);
            std::lock_guard<std::mutex> lock(mutex_);
            stats_.state = TransportState::Reconnecting;
            stats_.lastError = "USB3 device removed during Bulk IN";
            continue;
        }
        if(st != Usb3BulkStatus::Ok || rxLen == 0) {
            continue;
        }

        std::array<double, kMaxWaveChannels> fbVolts{};
        double fbTb = 1e-6;
        double fbRate = 250e6;
        FrameRecorder* rec = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            fbVolts = fallbackVoltsPerDiv_;
            fbTb = fallbackTimebaseSecPerDiv_;
            fbRate = fallbackSampleRateHz_;
            rec = recorder_;
        }

        if(!decodeWaveFrame(urbBuf.data(), rxLen, fbVolts, fbTb, fbRate, *decoded)) {
            std::lock_guard<std::mutex> lock(mutex_);
            ++stats_.crcErrors;
            continue;
        }

        if(rec != nullptr) {
            (void)rec->writeRawFrame(urbBuf.data(), rxLen);
        }

        const std::uint32_t seq = decoded->header.seq;
        std::uint64_t seqGapInc = 0;
        if(hasPrevSeq && seq != prevSeq + 1U) {
            seqGapInc = 1;
        }
        hasPrevSeq = true;
        prevSeq = seq;

        const bool pushed = frameRing_.tryPushInPlace([&](DecodedWaveFrame& slot) {
            slot = *decoded;
            return true;
        });
        ++windowFrames;
        windowBytes += rxLen;
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double>(now - windowStart).count();

        std::lock_guard<std::mutex> lock(mutex_);
        ++stats_.rxFrames;
        stats_.rxBytes += rxLen;
        if(!pushed) ++stats_.droppedFrames;
        stats_.seqGaps += seqGapInc;
        if(dt >= 0.25) {
            stats_.measuredFps = static_cast<double>(windowFrames) / dt;
            stats_.measuredMbps = (static_cast<double>(windowBytes) * 8.0) / (dt * 1e6);
            windowStart = now;
            windowFrames = 0;
            windowBytes = 0;
        }
    }
}

std::unique_ptr<ITransport> createTransport(const TransportConfig& config)
{
    switch(config.mode) {
        case DeviceMode::Tcp: return std::make_unique<TcpDebugTransport>(config);
        case DeviceMode::Mock: return std::make_unique<MockUsbTransport>(config);
        case DeviceMode::Usb3: return std::make_unique<Usb3Transport>(config);
        case DeviceMode::Sim: return nullptr;
    }
    return nullptr;
}

const char* deviceModeName(DeviceMode mode)
{
    switch(mode) {
        case DeviceMode::Sim: return "SIM";
        case DeviceMode::Mock: return "MOCK";
        case DeviceMode::Tcp: return "TCP";
        case DeviceMode::Usb3: return "USB3";
    }
    return "SIM";
}

} // namespace freescope::pc_host
