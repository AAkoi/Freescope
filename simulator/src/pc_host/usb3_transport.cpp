#include "pc_host/usb3_transport.hpp"
#include "pc_host/mock_usb_transport.hpp"
#include "pc_host/tcp_debug_transport.hpp"

#include <cstdio>

namespace freescope::pc_host {

Usb3Transport::Usb3Transport(TransportConfig config)
    : config_(std::move(config))
{
    char ep[64]{};
    std::snprintf(ep, sizeof(ep), "usb3://%04X:%04X (EP 0x%02X/0x%02X)",
                  kDefaultVendorId, kDefaultProductId, kBulkInEndpoint, kBulkOutEndpoint);
    stats_.modeLabel = "USB3";
    stats_.endpoint = ep;
    stats_.lastError = "USB 3.0 (CH32H417WEU6) backend reserved — pending Stage-3 hardware/WinUSB";
}

bool Usb3Transport::start()
{
    state_.store(TransportState::Unavailable, std::memory_order_release);
    std::lock_guard<std::mutex> lock(mutex_);
    stats_.state = TransportState::Unavailable;
    stats_.lastError = "USB 3.0 (CH32H417WEU6) backend reserved — pending Stage-3 hardware/WinUSB";
    return false;
}

void Usb3Transport::stop()
{
    state_.store(TransportState::Disconnected, std::memory_order_release);
    std::lock_guard<std::mutex> lock(mutex_);
    stats_.state = TransportState::Disconnected;
}

TransportState Usb3Transport::state() const
{
    return state_.load(std::memory_order_acquire);
}

void Usb3Transport::enqueueCommand(std::string)
{
    std::lock_guard<std::mutex> lock(mutex_);
    ++stats_.commandErrors;
}

bool Usb3Transport::sendCommandSync(std::string_view, std::string& response, int)
{
    response = "ERR USB3_RESERVED";
    std::lock_guard<std::mutex> lock(mutex_);
    ++stats_.commandErrors;
    return false;
}

bool Usb3Transport::popLatestFrame(DecodedWaveFrame&, std::uint64_t&)
{
    return false;
}

void Usb3Transport::setFallbackScaling(const std::array<double, kMaxWaveChannels>&, double, double)
{
}

void Usb3Transport::setRecorder(FrameRecorder*)
{
}

TransportStats Usb3Transport::stats() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    TransportStats copy = stats_;
    copy.state = state_.load(std::memory_order_acquire);
    return copy;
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
