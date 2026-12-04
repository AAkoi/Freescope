#include "pc_host/mock_usb_transport.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <vector>

namespace freescope::pc_host {
namespace {

constexpr double kPi = 3.14159265358979323846;

std::string trimLine(std::string_view text)
{
    std::size_t a = 0;
    while(a < text.size() && (text[a] == ' ' || text[a] == '\t' || text[a] == '\r' || text[a] == '\n')) ++a;
    std::size_t b = text.size();
    while(b > a && (text[b - 1] == ' ' || text[b - 1] == '\t' || text[b - 1] == '\r' || text[b - 1] == '\n')) --b;
    return std::string(text.substr(a, b - a));
}

bool startsWith(const std::string& s, const char* prefix)
{
    const std::size_t n = std::strlen(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

} // namespace

MockUsbTransport::MockUsbTransport(TransportConfig config)
    : config_(std::move(config))
{
    streamFps_ = std::clamp(config_.streamFps, 1, 1000);
    deviceState_.valid = true;
    deviceState_.acqMode = 1;
    deviceState_.sampleRateHz = 100000000ULL;
    deviceState_.depthPoints = static_cast<std::uint32_t>(std::clamp(config_.streamDepth, 64, 16384));
    deviceState_.timebaseNsDiv = 1000;
    deviceState_.channelMask = 0x0F;
    deviceState_.trigSource = 0;
    deviceState_.trigLevelMv = 0;
    deviceState_.trigRising = true;
    deviceState_.crcEnabled = config_.crcEnabled;
    deviceState_.channels[0] = {true, 200, 0};
    deviceState_.channels[1] = {true, 200, 0};
    deviceState_.channels[2] = {true, 100, 0};
    deviceState_.channels[3] = {false, 200, 0};
    deviceState_.channelMask = 0x07;
    deviceState_.hasMeas = true;
    /* Authoritative full-rate metrics for C1 500kHz Sine, C2 800kHz Sine, C3 500kHz 50% Square, C4 250kHz 22% Pulse (0.80 Vpp). */
    deviceState_.meas[0] = {500000.0, 0.80, 0.2828427, 0.0};
    deviceState_.meas[1] = {800000.0, 0.80, 0.2828427, 0.0};
    deviceState_.meas[2] = {500000.0, 0.80, 0.40, 0.0};
    deviceState_.meas[3] = {250000.0, 0.80, 0.40, -0.224};

    stats_.modeLabel = "MOCK";
    stats_.endpoint = "mock://usb3-v2";
    stats_.deviceIdn = "Freescope,MockUSB3-V2,0001,v0.2-mock";
    stats_.remoteState = deviceState_;
    stats_.remoteStateVersion = 1;
}

MockUsbTransport::~MockUsbTransport()
{
    stop();
}

bool MockUsbTransport::start()
{
    if(worker_.joinable()) return true;
    stopRequested_.store(false, std::memory_order_release);
    state_.store(TransportState::Connected, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stats_.state = TransportState::Connected;
        stats_.lastError.clear();
    }
    worker_ = std::thread(&MockUsbTransport::producerLoop, this);
    return true;
}

void MockUsbTransport::stop()
{
    stopRequested_.store(true, std::memory_order_release);
    if(worker_.joinable()) worker_.join();
    state_.store(TransportState::Disconnected, std::memory_order_release);
    std::lock_guard<std::mutex> lock(mutex_);
    stats_.state = TransportState::Disconnected;
    stats_.measuredFps = 0.0;
    stats_.measuredMbps = 0.0;
}

TransportState MockUsbTransport::state() const
{
    return state_.load(std::memory_order_acquire);
}

void MockUsbTransport::enqueueCommand(std::string command)
{
    std::lock_guard<std::mutex> lock(mutex_);
    (void)handleCommandLocked(command);
}

bool MockUsbTransport::sendCommandSync(std::string_view command, std::string& response, int)
{
    std::lock_guard<std::mutex> lock(mutex_);
    response = handleCommandLocked(command);
    return !response.empty();
}

bool MockUsbTransport::popLatestFrame(DecodedWaveFrame& out, std::uint64_t& skippedForDisplay)
{
    return ring_.popLatest(out, skippedForDisplay);
}

void MockUsbTransport::setFallbackScaling(const std::array<double, kMaxWaveChannels>&, double, double)
{
}

void MockUsbTransport::setRecorder(FrameRecorder* recorder)
{
    recorder_.store(recorder, std::memory_order_release);
}

TransportStats MockUsbTransport::stats() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    TransportStats copy = stats_;
    copy.state = state_.load(std::memory_order_acquire);
    return copy;
}

std::string MockUsbTransport::formatStateJsonLocked() const
{
    std::ostringstream oss;
    oss << "{\"acq\":\"" << (deviceState_.acqMode == 1 ? "RUN" : (deviceState_.acqMode == 2 ? "SINGLE" : "STOP"))
        << "\",\"rate\":" << deviceState_.sampleRateHz
        << ",\"depth\":" << deviceState_.depthPoints
        << ",\"tb_ns\":" << deviceState_.timebaseNsDiv
        << ",\"mask\":" << static_cast<unsigned>(deviceState_.channelMask)
        << ",\"trig_src\":" << static_cast<unsigned>(deviceState_.trigSource + 1)
        << ",\"trig_mv\":" << deviceState_.trigLevelMv
        << ",\"trig_edge\":\"" << (deviceState_.trigRising ? "RISE" : "FALL")
        << "\",\"crc\":" << (deviceState_.crcEnabled ? 1 : 0)
        << ",\"ch\":[";
    for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
        if(ch != 0) oss << ',';
        oss << "{\"on\":" << (deviceState_.channels[ch].enabled ? 1 : 0)
            << ",\"mv\":" << deviceState_.channels[ch].voltsPerDivMv
            << ",\"off\":" << deviceState_.channels[ch].offsetMv << '}';
    }
    oss << "],\"meas\":[";
    for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
        if(ch != 0) oss << ',';
        const auto& m = deviceState_.meas[ch];
        oss << '[' << static_cast<long long>(std::llround(m.frequencyHz))
            << ',' << static_cast<long long>(std::llround(m.peakToPeakVolts * 1e6))
            << ',' << static_cast<long long>(std::llround(m.rmsVolts * 1e6))
            << ',' << static_cast<long long>(std::llround(m.meanVolts * 1e6)) << ']';
    }
    oss << "]}";
    return oss.str();
}

std::string MockUsbTransport::handleCommandLocked(std::string_view raw)
{
    const std::string cmd = trimLine(raw);
    ++stats_.commandsSent;

    if(cmd == "*IDN?") return stats_.deviceIdn;
    if(cmd == "STATE?") return formatStateJsonLocked();
    if(cmd == "ACQ:MODE?") {
        return deviceState_.acqMode == 1 ? "RUN" : (deviceState_.acqMode == 2 ? "SINGLE" : "STOP");
    }
    if(startsWith(cmd, "ACQ:MODE ")) {
        const std::string arg = trimLine(cmd.substr(9));
        if(arg == "RUN") { deviceState_.acqMode = 1; streaming_ = true; }
        else if(arg == "STOP") { deviceState_.acqMode = 0; }
        else if(arg == "SINGLE") { deviceState_.acqMode = 2; streaming_ = true; }
        else { ++stats_.commandErrors; return "ERR BAD_ARG"; }
        stats_.remoteState = deviceState_;
        ++stats_.remoteStateVersion;
        return "OK";
    }
    if(cmd == "ACQ:AUTO") {
        deviceState_.acqMode = 1;
        deviceState_.timebaseNsDiv = 1000;
        deviceState_.trigSource = 0;
        deviceState_.trigLevelMv = 0;
        deviceState_.trigRising = true;
        for(auto& ch : deviceState_.channels) { ch.voltsPerDivMv = 200; ch.offsetMv = 0; }
        stats_.remoteState = deviceState_;
        ++stats_.remoteStateVersion;
        return "OK";
    }
    if(startsWith(cmd, "ACQ:DEPTH ")) {
        const int v = std::atoi(cmd.c_str() + 10);
        if(v < 64 || v > 16384) { ++stats_.commandErrors; return "ERR RANGE"; }
        deviceState_.depthPoints = static_cast<std::uint32_t>(v);
        stats_.remoteState = deviceState_;
        ++stats_.remoteStateVersion;
        return "OK";
    }
    if(startsWith(cmd, "TIM:SCALE ")) {
        const long long v = std::atoll(cmd.c_str() + 10);
        if(v < 20 || v > 500000000LL) { ++stats_.commandErrors; return "ERR RANGE"; }
        deviceState_.timebaseNsDiv = static_cast<std::uint32_t>(v);
        stats_.remoteState = deviceState_;
        ++stats_.remoteStateVersion;
        return "OK";
    }
    if(startsWith(cmd, "TRIG:SOUR ")) {
        const int v = std::atoi(cmd.c_str() + 10);
        if(v < 1 || v > 4) { ++stats_.commandErrors; return "ERR RANGE"; }
        deviceState_.trigSource = static_cast<std::uint8_t>(v - 1);
        stats_.remoteState = deviceState_;
        ++stats_.remoteStateVersion;
        return "OK";
    }
    if(startsWith(cmd, "TRIG:LEVEL ")) {
        const int v = std::atoi(cmd.c_str() + 11);
        if(v < -10000 || v > 10000) { ++stats_.commandErrors; return "ERR RANGE"; }
        deviceState_.trigLevelMv = v;
        stats_.remoteState = deviceState_;
        ++stats_.remoteStateVersion;
        return "OK";
    }
    if(startsWith(cmd, "TRIG:EDGE ")) {
        const std::string arg = trimLine(cmd.substr(10));
        if(arg == "RISE") deviceState_.trigRising = true;
        else if(arg == "FALL") deviceState_.trigRising = false;
        else { ++stats_.commandErrors; return "ERR BAD_ARG"; }
        stats_.remoteState = deviceState_;
        ++stats_.remoteStateVersion;
        return "OK";
    }
    if(cmd.size() >= 10 && cmd[0] == 'C' && cmd[1] == 'H' && cmd[2] >= '1' && cmd[2] <= '4') {
        const std::size_t ch = static_cast<std::size_t>(cmd[2] - '1');
        const std::string rest = cmd.substr(3);
        if(startsWith(rest, ":STATE ")) {
            const std::string arg = trimLine(rest.substr(7));
            const bool on = (arg == "ON" || arg == "1");
            deviceState_.channels[ch].enabled = on;
            if(on) deviceState_.channelMask |= static_cast<std::uint8_t>(1U << ch);
            else deviceState_.channelMask &= static_cast<std::uint8_t>(~(1U << ch));
            stats_.remoteState = deviceState_;
            ++stats_.remoteStateVersion;
            return "OK";
        }
        if(startsWith(rest, ":SCALE ")) {
            const int mv = std::atoi(rest.c_str() + 7);
            if(mv < 10 || mv > 5000) { ++stats_.commandErrors; return "ERR RANGE"; }
            deviceState_.channels[ch].voltsPerDivMv = static_cast<std::uint32_t>(mv);
            stats_.remoteState = deviceState_;
            ++stats_.remoteStateVersion;
            return "OK";
        }
        if(startsWith(rest, ":TIM:SCALE ")) {
            const long long v = std::atoll(rest.c_str() + 11);
            if(v < 20 || v > 500000000LL) { ++stats_.commandErrors; return "ERR RANGE"; }
            deviceState_.timebaseNsDiv = static_cast<std::uint32_t>(v);
            stats_.remoteState = deviceState_;
            ++stats_.remoteStateVersion;
            return "OK";
        }
        if(startsWith(rest, ":OFFSET ")) {
            const int mv = std::atoi(rest.c_str() + 8);
            if(mv < -5000 || mv > 5000) { ++stats_.commandErrors; return "ERR RANGE"; }
            deviceState_.channels[ch].offsetMv = mv;
            stats_.remoteState = deviceState_;
            ++stats_.remoteStateVersion;
            return "OK";
        }
    }
    if(startsWith(cmd, "STREAM:CRC ")) {
        const std::string arg = trimLine(cmd.substr(11));
        deviceState_.crcEnabled = (arg != "OFF" && arg != "0");
        return "OK";
    }
    if(startsWith(cmd, "STREAM:START")) {
        streaming_ = true;
        return "OK";
    }
    if(cmd == "STREAM:STOP") {
        streaming_ = false;
        return "OK";
    }
    ++stats_.commandErrors;
    return "ERR UNKNOWN";
}

void MockUsbTransport::producerLoop()
{
    std::vector<std::uint8_t> wireBuf(kMaxWaveFrameBytes);
    auto windowStart = std::chrono::steady_clock::now();
    std::uint64_t windowFrames = 0;
    std::uint64_t windowBytes = 0;

    while(!stopRequested_.load(std::memory_order_acquire)) {
        RemoteScopeState cfg{};
        bool active = false;
        int fps = 60;
        std::uint32_t seq = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cfg = deviceState_;
            active = streaming_ && (cfg.acqMode != 0);
            fps = streamFps_;
            if(active) {
                seq = seq_++;
                if(cfg.acqMode == 2) {
                    /* SINGLE shot emits one frame then stops. */
                    deviceState_.acqMode = 0;
                    stats_.remoteState = deviceState_;
                    ++stats_.remoteStateVersion;
                }
            }
        }

        if(!active) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            continue;
        }

        const std::uint8_t mask = (cfg.channelMask & 0x0FU) != 0 ? static_cast<std::uint8_t>(cfg.channelMask & 0x0FU) : 0x01U;
        const std::size_t chCount = countActiveChannels(mask);
        const std::size_t pts = std::clamp<std::size_t>(cfg.depthPoints, 64, kMaxWaveDepth);
        const std::size_t payloadBytes = chCount * pts;
        std::uint8_t* payload = wireBuf.data() + kWaveV2HeaderBytes;

        /* Keep simulated BNC input frequencies & 0.80 Vpp amplitude physically fixed across all
           timebases (eliminating the old cycles clamp[1..32] frequency drift at >= 5 us/div). */
        static constexpr double kMockFreqHz[kMaxWaveChannels] = {0.50e6, 0.80e6, 0.50e6, 0.25e6};
        static constexpr double kMockPeakV = 0.40;
        const double windowSec = std::max(200.0e-9, static_cast<double>(cfg.timebaseNsDiv) * 10.0e-9);
        const double trigNorm = std::clamp(static_cast<double>(cfg.trigLevelMv) / 400.0, -1.0, 1.0);
        const double trigPhase = cfg.trigRising ? std::asin(trigNorm) : (kPi - std::asin(trigNorm));
        const double animSec = static_cast<double>(seq) * 0.05e-6;

        std::size_t at = 0;
        for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
            if((mask & (1U << ch)) == 0U) continue;
            const double scaleV = std::max<double>(0.01, static_cast<double>(cfg.channels[ch].voltsPerDivMv) * 1e-3);
            const double codesPerVolt = 125.0 / (5.0 * scaleV);
            const double freq = kMockFreqHz[ch];
            const double chPhase = (ch == cfg.trigSource) ? trigPhase : (static_cast<double>(ch) * 0.8 + 2.0 * kPi * freq * animSec);
            for(std::size_t i = 0; i < pts; ++i) {
                const double t = (pts > 1u) ? ((static_cast<double>(i) / static_cast<double>(pts - 1u) - 0.5) * windowSec) : 0.0;
                const double theta = 2.0 * kPi * freq * t + chPhase;
                double raw = 0.0;
                if(ch == 0 || ch == 1) {
                    raw = std::sin(theta);
                } else if(ch == 2) {
                    raw = (std::sin(theta) >= 0.0) ? 1.0 : -1.0;
                } else {
                    const double cyc = theta / (2.0 * kPi);
                    const double u = cyc - std::floor(cyc);
                    raw = (u < 0.22) ? 1.0 : -1.0;
                }
                const int s = std::clamp(static_cast<int>(std::lround(raw * kMockPeakV * codesPerVolt)), -127, 127);
                payload[at++] = static_cast<std::uint8_t>(static_cast<std::int8_t>(s));
            }
        }

        const auto nowNs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());

        WaveHeader hdr{};
        hdr.magic = kWaveMagic;
        hdr.version = kWaveV2Version;
        hdr.headerBytes = kWaveV2HeaderBytes;
        hdr.seq = seq;
        hdr.timestampUs = static_cast<std::uint32_t>((nowNs / 1000ULL) & 0xFFFFFFFFULL);
        hdr.channelMask = mask;
        hdr.sampleFormat = 0;
        hdr.flags = kWaveFlagTriggered | (cfg.crcEnabled ? kWaveFlagCrcValid : 0U);
        hdr.pointCount = static_cast<std::uint32_t>(pts);
        hdr.payloadBytes = static_cast<std::uint32_t>(payloadBytes);
        hdr.payloadCrc32 = cfg.crcEnabled ? ieeeCrc32(payload, payloadBytes) : 0U;

        WaveMetaV2 meta{};
        meta.sampleRateHz = cfg.sampleRateHz;
        meta.timebaseNsDiv = cfg.timebaseNsDiv;
        meta.trigLevelUv = cfg.trigLevelMv * 1000;
        meta.acqMode = cfg.acqMode;
        meta.trigSource = cfg.trigSource;
        meta.trigEdge = cfg.trigRising ? 0 : 1;
        for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
            meta.voltsPerDivUv[ch] = cfg.channels[ch].voltsPerDivMv * 1000U;
            meta.offsetUv[ch] = cfg.channels[ch].offsetMv * 1000;
        }
        packWaveHeaderV2(hdr, meta, wireBuf.data(), wireBuf.size());

        const std::size_t totalBytes = kWaveV2HeaderBytes + payloadBytes;
        if(auto* rec = recorder_.load(std::memory_order_acquire)) {
            rec->writeRawFrame(wireBuf.data(), totalBytes);
        }

        const std::array<double, kMaxWaveChannels> fbVolts{{0.2, 0.2, 0.2, 0.2}};
        const bool pushed = ring_.tryPushInPlace([&](DecodedWaveFrame& slot) {
            if(!decodeWaveFrame(wireBuf.data(), totalBytes, fbVolts, 1e-6, 100.0e6, slot)) {
                return false;
            }
            slot.receiveTimestampNs = nowNs;
            return true;
        });

        ++windowFrames;
        windowBytes += totalBytes;
        const auto now = std::chrono::steady_clock::now();
        const double dtSec = std::chrono::duration<double>(now - windowStart).count();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stats_.rxBytes += totalBytes;
            if(pushed) ++stats_.rxFrames;
            else ++stats_.droppedFrames;
            if(dtSec >= 0.5) {
                stats_.measuredFps = static_cast<double>(windowFrames) / dtSec;
                stats_.measuredMbps = (static_cast<double>(windowBytes) * 8.0) / (dtSec * 1e6);
                windowStart = now;
                windowFrames = 0;
                windowBytes = 0;
            }
        }

        const int sleepMs = std::max(1, 1000 / std::max(1, fps));
        std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
    }
}

} // namespace freescope::pc_host
