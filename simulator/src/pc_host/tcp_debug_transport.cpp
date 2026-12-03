#include "pc_host/tcp_debug_transport.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace freescope::pc_host {
namespace {

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket kInvalidSock = INVALID_SOCKET;

struct WinsockGuard {
    WinsockGuard()
    {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    ~WinsockGuard()
    {
        WSACleanup();
    }
};

void ensureNetworkInit()
{
    static WinsockGuard guard;
    (void)guard;
}

void closeNativeSocket(std::intptr_t s)
{
    if(s != -1) {
        ::shutdown(static_cast<NativeSocket>(s), SD_BOTH);
        ::closesocket(static_cast<NativeSocket>(s));
    }
}

void setSocketTimeouts(NativeSocket sock, int rxMs, int txMs)
{
    const DWORD r = static_cast<DWORD>(rxMs);
    const DWORD t = static_cast<DWORD>(txMs);
    ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&r), sizeof(r));
    ::setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&t), sizeof(t));
}

bool setNonBlocking(NativeSocket sock, bool nonBlocking)
{
    u_long mode = nonBlocking ? 1UL : 0UL;
    return ::ioctlsocket(sock, FIONBIO, &mode) == 0;
}

bool lastErrorInProgress()
{
    const int err = WSAGetLastError();
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
}

bool lastErrorTimedOut()
{
    const int err = WSAGetLastError();
    return err == WSAETIMEDOUT || err == WSAEWOULDBLOCK;
}
#else
using NativeSocket = int;
constexpr NativeSocket kInvalidSock = -1;

void ensureNetworkInit() {}

void closeNativeSocket(std::intptr_t s)
{
    if(s != -1) {
        ::shutdown(static_cast<NativeSocket>(s), SHUT_RDWR);
        ::close(static_cast<NativeSocket>(s));
    }
}

void setSocketTimeouts(NativeSocket sock, int rxMs, int txMs)
{
    timeval r{rxMs / 1000, (rxMs % 1000) * 1000};
    timeval t{txMs / 1000, (txMs % 1000) * 1000};
    ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &r, sizeof(r));
    ::setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof(t));
}

bool setNonBlocking(NativeSocket sock, bool nonBlocking)
{
    const int flags = ::fcntl(sock, F_GETFL, 0);
    if(flags < 0) return false;
    return ::fcntl(sock, F_SETFL, nonBlocking ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK)) == 0;
}

bool lastErrorInProgress()
{
    return errno == EINPROGRESS || errno == EWOULDBLOCK;
}

bool lastErrorTimedOut()
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}
#endif

NativeSocket connectWithTimeout(const std::string& host, std::uint16_t port, int timeoutMs,
                                int rcvBufBytes, bool noDelay)
{
    ensureNetworkInit();
    NativeSocket sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if(sock == kInvalidSock) {
        return kInvalidSock;
    }

    if(noDelay) {
        const int flag = 1;
        ::setsockopt(sock, IPPROTO_TCP, TCP_NODELAY,
                     reinterpret_cast<const char*>(&flag), sizeof(flag));
    }
    if(rcvBufBytes > 0) {
        ::setsockopt(sock, SOL_SOCKET, SO_RCVBUF,
                     reinterpret_cast<const char*>(&rcvBufBytes), sizeof(rcvBufBytes));
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if(::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        closeNativeSocket(static_cast<std::intptr_t>(sock));
        return kInvalidSock;
    }

    if(!setNonBlocking(sock, true)) {
        closeNativeSocket(static_cast<std::intptr_t>(sock));
        return kInvalidSock;
    }

    const int rc = ::connect(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    if(rc != 0) {
        if(!lastErrorInProgress()) {
            closeNativeSocket(static_cast<std::intptr_t>(sock));
            return kInvalidSock;
        }
        fd_set writeSet;
        FD_ZERO(&writeSet);
        FD_SET(sock, &writeSet);
        timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
        const int sel = ::select(static_cast<int>(sock) + 1, nullptr, &writeSet, nullptr, &tv);
        if(sel <= 0) {
            closeNativeSocket(static_cast<std::intptr_t>(sock));
            return kInvalidSock;
        }
        int soErr = 0;
        socklen_t soLen = sizeof(soErr);
        if(::getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &soLen) != 0 ||
           soErr != 0) {
            closeNativeSocket(static_cast<std::intptr_t>(sock));
            return kInvalidSock;
        }
    }

    setNonBlocking(sock, false);
    return sock;
}

std::uint64_t steadyNowNs()
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

} // namespace

TcpDebugTransport::TcpDebugTransport(TransportConfig config)
    : config_(std::move(config))
{
    stats_.modeLabel = "TCP";
    stats_.endpoint = config_.host + ":" + std::to_string(config_.ctrlPort) + "/" +
                      std::to_string(config_.dataPort);
}

TcpDebugTransport::~TcpDebugTransport()
{
    stop();
}

bool TcpDebugTransport::start()
{
    if(ctrlThread_.joinable() || dataThread_.joinable()) {
        return true;
    }
    stopRequested_.store(false, std::memory_order_release);
    state_.store(TransportState::Connecting, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(statsMutex_);
        stats_.state = TransportState::Connecting;
        stats_.lastError.clear();
    }
    ctrlThread_ = std::thread(&TcpDebugTransport::controlLoop, this);
    dataThread_ = std::thread(&TcpDebugTransport::dataLoop, this);
    return true;
}

void TcpDebugTransport::stop()
{
    if(!ctrlThread_.joinable() && !dataThread_.joinable()) {
        state_.store(TransportState::Disconnected, std::memory_order_release);
        return;
    }
    /* Best-effort polite STREAM:STOP before tearing down sockets (never send SYST:TEARDOWN!). */
    if(state_.load(std::memory_order_acquire) == TransportState::Connected) {
        std::string ignored;
        sendCommandSync("STREAM:STOP", ignored, 250);
    }

    stopRequested_.store(true, std::memory_order_release);
    streamReady_.store(false, std::memory_order_release);
    cmdCv_.notify_all();
    closeControlAndData();

    if(dataThread_.joinable()) dataThread_.join();
    if(ctrlThread_.joinable()) ctrlThread_.join();

    {
        std::lock_guard<std::mutex> lock(cmdMutex_);
        while(!syncCommands_.empty()) {
            auto req = syncCommands_.front();
            syncCommands_.pop_front();
            req->ok = false;
            req->done = true;
        }
        asyncCommands_.clear();
    }
    cmdCv_.notify_all();

    state_.store(TransportState::Disconnected, std::memory_order_release);
    std::lock_guard<std::mutex> lock(statsMutex_);
    stats_.state = TransportState::Disconnected;
    stats_.measuredFps = 0.0;
    stats_.measuredMbps = 0.0;
}

TransportState TcpDebugTransport::state() const
{
    return state_.load(std::memory_order_acquire);
}

void TcpDebugTransport::enqueueCommand(std::string command)
{
    if(command.empty()) return;
    {
        std::lock_guard<std::mutex> lock(cmdMutex_);
        if(asyncCommands_.size() >= 64) {
            asyncCommands_.pop_front();
        }
        asyncCommands_.push_back(std::move(command));
    }
    cmdCv_.notify_one();
}

bool TcpDebugTransport::sendCommandSync(std::string_view command, std::string& response,
                                        int timeoutMs)
{
    if(stopRequested_.load(std::memory_order_acquire)) {
        return false;
    }
    auto req = std::make_shared<PendingSyncCommand>();
    req->command = std::string(command);
    {
        std::lock_guard<std::mutex> lock(cmdMutex_);
        syncCommands_.push_back(req);
    }
    cmdCv_.notify_one();

    std::unique_lock<std::mutex> lock(cmdMutex_);
    const bool completed = cmdCv_.wait_for(
        lock, std::chrono::milliseconds(timeoutMs), [&] { return req->done || stopRequested_.load(); });
    if(!completed || !req->ok) {
        return false;
    }
    response = req->response;
    return true;
}

bool TcpDebugTransport::popLatestFrame(DecodedWaveFrame& out, std::uint64_t& skippedForDisplay)
{
    return ring_.popLatest(out, skippedForDisplay);
}

void TcpDebugTransport::setFallbackScaling(
    const std::array<double, kMaxWaveChannels>& voltsPerDiv, double timebaseSecPerDiv,
    double sampleRateHz)
{
    std::lock_guard<std::mutex> lock(scaleMutex_);
    fallbackVoltsPerDiv_ = voltsPerDiv;
    if(timebaseSecPerDiv > 0.0) fallbackTimebaseSec_ = timebaseSecPerDiv;
    if(sampleRateHz > 0.0) fallbackSampleRateHz_ = sampleRateHz;
}

void TcpDebugTransport::setRecorder(FrameRecorder* recorder)
{
    recorder_.store(recorder, std::memory_order_release);
}

TransportStats TcpDebugTransport::stats() const
{
    std::lock_guard<std::mutex> lock(statsMutex_);
    TransportStats copy = stats_;
    copy.state = state_.load(std::memory_order_acquire);
    return copy;
}

void TcpDebugTransport::closeControlAndData()
{
    std::lock_guard<std::mutex> lock(sockMutex_);
    if(ctrlSock_ != -1) {
        closeNativeSocket(ctrlSock_);
        ctrlSock_ = -1;
    }
    if(dataSock_ != -1) {
        closeNativeSocket(dataSock_);
        dataSock_ = -1;
    }
}

bool TcpDebugTransport::connectControlSocket(std::intptr_t& sockOut)
{
    const NativeSocket s = connectWithTimeout(config_.host, config_.ctrlPort, 1200, 65536, true);
    if(s == kInvalidSock) return false;
    setSocketTimeouts(s, 1000, 1000);
    sockOut = static_cast<std::intptr_t>(s);
    std::lock_guard<std::mutex> lock(sockMutex_);
    ctrlSock_ = sockOut;
    return true;
}

bool TcpDebugTransport::connectDataSocket(std::intptr_t& sockOut)
{
    const NativeSocket s = connectWithTimeout(config_.host, config_.dataPort, 1200, 1024 * 1024, false);
    if(s == kInvalidSock) return false;
    setSocketTimeouts(s, 250, 1000);
    sockOut = static_cast<std::intptr_t>(s);
    std::lock_guard<std::mutex> lock(sockMutex_);
    dataSock_ = sockOut;
    return true;
}

bool TcpDebugTransport::exchangeLine(std::intptr_t sock, std::string_view cmd,
                                     std::string& response, int timeoutMs)
{
    if(sock == -1) return false;
    const auto native = static_cast<NativeSocket>(sock);
    setSocketTimeouts(native, timeoutMs, timeoutMs);

    std::string line(cmd);
    if(line.empty() || line.back() != '\n') line.push_back('\n');

    std::size_t sent = 0;
    while(sent < line.size()) {
        const auto n = ::send(native, line.data() + sent, static_cast<int>(line.size() - sent), 0);
        if(n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }

    response.clear();
    char ch = 0;
    while(response.size() < 2048) {
        const auto n = ::recv(native, &ch, 1, 0);
        if(n <= 0) return false;
        if(ch == '\r') continue;
        if(ch == '\n') return true;
        response.push_back(ch);
    }
    return false;
}

bool TcpDebugTransport::updateRemoteStateFromJson(std::string_view jsonText, std::intptr_t ctrlSock)
{
    RemoteScopeState parsed{};
    if(!parseStateJson(jsonText, parsed)) return true;

    if(parsed.refValid) {
        if(cachedRefData_.valid && cachedRefGen_ == parsed.refGen &&
           cachedRefData_.refGeneration == parsed.refGen) {
            parsed.refData = cachedRefData_;
        }
        else if(ctrlSock != -1) {
            std::string refResp;
            if(!exchangeLine(ctrlSock, "REF?", refResp, 1000)) {
                /* Tear down and reconnect on REF? I/O timeout so a late reply cannot desync subsequent lines. */
                return false;
            }
            RemoteRefData fetched{};
            if(parseRefLine(refResp, fetched) && fetched.refGeneration == parsed.refGen) {
                cachedRefData_ = fetched;
                cachedRefGen_ = parsed.refGen;
                parsed.refData = fetched;
            }
        }
    }
    else {
        cachedRefData_ = RemoteRefData{};
        cachedRefGen_ = 0;
    }

    {
        std::lock_guard<std::mutex> lock(scaleMutex_);
        for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
            if(parsed.channels[ch].voltsPerDivMv > 0) {
                fallbackVoltsPerDiv_[ch] = static_cast<double>(parsed.channels[ch].voltsPerDivMv) * 1e-3;
            }
        }
        if(parsed.timebaseNsDiv > 0) {
            fallbackTimebaseSec_ = static_cast<double>(parsed.timebaseNsDiv) * 1e-9;
        }
        if(parsed.sampleRateHz > 0) {
            fallbackSampleRateHz_ = static_cast<double>(parsed.sampleRateHz);
        }
    }
    std::lock_guard<std::mutex> lock(statsMutex_);
    stats_.remoteState = parsed;
    ++stats_.remoteStateVersion;
    return true;
}

void TcpDebugTransport::controlLoop()
{
    bool hadConnection = false;
    while(!stopRequested_.load(std::memory_order_acquire)) {
        state_.store(hadConnection ? TransportState::Reconnecting : TransportState::Connecting,
                     std::memory_order_release);
        streamReady_.store(false, std::memory_order_release);

        std::intptr_t ctrlSock = -1;
        if(!connectControlSocket(ctrlSock)) {
            {
                std::lock_guard<std::mutex> lock(statsMutex_);
                stats_.lastError = "Unable to connect " + config_.host + ":" + std::to_string(config_.ctrlPort);
            }
            std::unique_lock<std::mutex> lock(cmdMutex_);
            while(!syncCommands_.empty()) {
                auto req = syncCommands_.front();
                syncCommands_.pop_front();
                req->ok = false;
                req->done = true;
            }
            cmdCv_.notify_all();
            cmdCv_.wait_for(lock, std::chrono::milliseconds(1000),
                            [&] { return stopRequested_.load(std::memory_order_acquire); });
            continue;
        }

        std::string idn;
        if(!exchangeLine(ctrlSock, "*IDN?", idn, 1500)) {
            closeControlAndData();
            continue;
        }
        const std::uint64_t epoch = connectionEpoch_.fetch_add(1, std::memory_order_acq_rel) + 1;
        {
            std::lock_guard<std::mutex> lock(statsMutex_);
            stats_.deviceIdn = idn;
            stats_.lastError.clear();
            stats_.remoteState = RemoteScopeState{};
            stats_.connectionEpoch = epoch;
        }
        cachedRefData_ = RemoteRefData{};
        cachedRefGen_ = 0;

        /* Query Zynq N2 STATE? (falls back gracefully if board is N1). */
        std::string stateResp;
        if(exchangeLine(ctrlSock, "STATE?", stateResp, 1000) && !stateResp.empty() && stateResp[0] == '{') {
            if(!updateRemoteStateFromJson(stateResp, ctrlSock)) {
                closeControlAndData();
                continue;
            }
        }

        /* Configure streaming parameters and activate TCP waveform stream. */
        std::string reply;
        const int depth = std::clamp(config_.streamDepth, 64, 16384);
        const int fps = std::clamp(config_.streamFps, 1, 1000);
        (void)exchangeLine(ctrlSock, "ACQ:DEPTH " + std::to_string(depth), reply, 1000);
        (void)exchangeLine(ctrlSock, config_.crcEnabled ? "STREAM:CRC ON" : "STREAM:CRC OFF", reply, 1000);

        hadConnection = true;
        state_.store(TransportState::Connected, std::memory_order_release);
        streamReady_.store(true, std::memory_order_release);

        /* Give data thread a brief moment to connect :5026 before issuing STREAM:START TCP. */
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        if(!exchangeLine(ctrlSock, "STREAM:START TCP " + std::to_string(fps), reply, 1000)) {
            closeControlAndData();
            continue;
        }

        auto lastActivity = std::chrono::steady_clock::now();
        bool linkAlive = true;

        while(linkAlive && !stopRequested_.load(std::memory_order_acquire)) {
            std::string asyncCmd;
            std::shared_ptr<PendingSyncCommand> syncReq;
            {
                std::unique_lock<std::mutex> lock(cmdMutex_);
                cmdCv_.wait_for(lock, std::chrono::milliseconds(150), [&] {
                    return stopRequested_.load(std::memory_order_acquire) ||
                           !syncCommands_.empty() || !asyncCommands_.empty();
                });
                if(!syncCommands_.empty()) {
                    syncReq = syncCommands_.front();
                    syncCommands_.pop_front();
                }
                else if(!asyncCommands_.empty()) {
                    asyncCmd = std::move(asyncCommands_.front());
                    asyncCommands_.pop_front();
                }
            }

            if(syncReq) {
                std::string resp;
                const bool ok = exchangeLine(ctrlSock, syncReq->command, resp, 1200);
                syncReq->response = resp;
                syncReq->ok = ok;
                syncReq->done = true;
                cmdCv_.notify_all();
                {
                    std::lock_guard<std::mutex> lock(statsMutex_);
                    ++stats_.commandsSent;
                    if(!ok) ++stats_.commandErrors;
                }
                if(!ok) {
                    linkAlive = false;
                }
                else {
                    lastActivity = std::chrono::steady_clock::now();
                    if(syncReq->command == "STATE?" && !resp.empty() && resp[0] == '{') {
                        if(!updateRemoteStateFromJson(resp, ctrlSock)) {
                            linkAlive = false;
                        }
                    }
                }
                continue;
            }

            if(!asyncCmd.empty()) {
                std::string resp;
                const bool ok = exchangeLine(ctrlSock, asyncCmd, resp, 1200);
                {
                    std::lock_guard<std::mutex> lock(statsMutex_);
                    ++stats_.commandsSent;
                    if(!ok || resp.rfind("ERR", 0) == 0) {
                        ++stats_.commandErrors;
                        stats_.lastError = ok ? ("Board rejected '" + asyncCmd + "': " + resp)
                                              : "Control link dropped";
                    }
                }
                if(!ok) {
                    linkAlive = false;
                }
                else {
                    lastActivity = std::chrono::steady_clock::now();
                }
                continue;
            }

            /* Periodic 3 s keepalive + state sync (safely under Zynq's 10 s control idle timeout). */
            const auto now = std::chrono::steady_clock::now();
            if(std::chrono::duration_cast<std::chrono::milliseconds>(now - lastActivity).count() >= 3000) {
                std::string resp;
                if(exchangeLine(ctrlSock, "STATE?", resp, 1000)) {
                    lastActivity = now;
                    if(!resp.empty() && resp[0] == '{') {
                        if(!updateRemoteStateFromJson(resp, ctrlSock)) {
                            linkAlive = false;
                        }
                    }
                }
                else {
                    linkAlive = false;
                }
            }
        }

        streamReady_.store(false, std::memory_order_release);
        closeControlAndData();
    }
}

bool TcpDebugTransport::recvExact(std::intptr_t sock, std::uint8_t* dst, std::size_t len)
{
    const auto native = static_cast<NativeSocket>(sock);
    std::size_t got = 0;
    while(got < len) {
        if(stopRequested_.load(std::memory_order_acquire) ||
           !streamReady_.load(std::memory_order_acquire)) {
            return false;
        }
        const auto n = ::recv(native, reinterpret_cast<char*>(dst + got),
                              static_cast<int>(len - got), 0);
        if(n > 0) {
            got += static_cast<std::size_t>(n);
            continue;
        }
        if(n == 0) return false;
        if(lastErrorTimedOut()) continue;
        return false;
    }
    return true;
}

bool TcpDebugTransport::syncMagic(std::intptr_t sock, std::uint8_t headerOut[4])
{
    static constexpr std::uint8_t kMagicBytes[4] = {0x46, 0x57, 0x53, 0x46};
    std::size_t matched = 0;
    while(matched < 4) {
        std::uint8_t b = 0;
        if(!recvExact(sock, &b, 1)) return false;
        if(b == kMagicBytes[matched]) {
            headerOut[matched++] = b;
        }
        else if(b == kMagicBytes[0]) {
            headerOut[0] = b;
            matched = 1;
        }
        else {
            matched = 0;
        }
    }
    return true;
}

void TcpDebugTransport::dataLoop()
{
    std::vector<std::uint8_t> rawBuf(kMaxWaveFrameBytes);
    while(!stopRequested_.load(std::memory_order_acquire)) {
        if(!streamReady_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            continue;
        }

        const std::uint64_t dataEpoch = connectionEpoch_.load(std::memory_order_acquire);
        std::intptr_t dataSock = -1;
        if(!connectDataSocket(dataSock)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        if(connectionEpoch_.load(std::memory_order_acquire) != dataEpoch) {
            std::lock_guard<std::mutex> lock(sockMutex_);
            if(dataSock_ == dataSock) {
                closeNativeSocket(dataSock_);
                dataSock_ = -1;
            }
            continue;
        }

        bool haveSeq = false;
        std::uint32_t expectedSeq = 0;
        auto windowStart = std::chrono::steady_clock::now();
        std::uint64_t windowFrames = 0;
        std::uint64_t windowBytes = 0;

        while(!stopRequested_.load(std::memory_order_acquire) &&
              streamReady_.load(std::memory_order_acquire) &&
              connectionEpoch_.load(std::memory_order_acquire) == dataEpoch) {
            if(!syncMagic(dataSock, rawBuf.data())) break;
            if(!recvExact(dataSock, rawBuf.data() + 4, kWaveV1HeaderBytes - 4)) break;

            const auto version = static_cast<std::uint16_t>(rawBuf[4] | (rawBuf[5] << 8));
            const auto headerBytes = static_cast<std::uint16_t>(rawBuf[6] | (rawBuf[7] << 8));
            const std::uint32_t payloadBytes =
                static_cast<std::uint32_t>(rawBuf[24]) |
                (static_cast<std::uint32_t>(rawBuf[25]) << 8) |
                (static_cast<std::uint32_t>(rawBuf[26]) << 16) |
                (static_cast<std::uint32_t>(rawBuf[27]) << 24);

            const bool validV1 = (version == kWaveV1Version && headerBytes == kWaveV1HeaderBytes);
            const bool validV2 = (version == kWaveV2Version && headerBytes == kWaveV2HeaderBytes);
            if((!validV1 && !validV2) ||
               static_cast<std::size_t>(headerBytes) + payloadBytes > rawBuf.size()) {
                std::lock_guard<std::mutex> lock(statsMutex_);
                ++stats_.droppedFrames;
                continue;
            }

            if(validV2) {
                if(!recvExact(dataSock, rawBuf.data() + kWaveV1HeaderBytes,
                              kWaveV2HeaderBytes - kWaveV1HeaderBytes)) {
                    break;
                }
            }
            if(payloadBytes > 0 && !recvExact(dataSock, rawBuf.data() + headerBytes, payloadBytes)) {
                break;
            }

            const std::size_t totalBytes = static_cast<std::size_t>(headerBytes) + payloadBytes;
            if(auto* rec = recorder_.load(std::memory_order_acquire)) {
                rec->writeRawFrame(rawBuf.data(), totalBytes);
            }

            std::array<double, kMaxWaveChannels> fbVolts{};
            double fbTimebase = 1e-6;
            double fbRate = 100.0e6;
            {
                std::lock_guard<std::mutex> lock(scaleMutex_);
                fbVolts = fallbackVoltsPerDiv_;
                fbTimebase = fallbackTimebaseSec_;
                fbRate = fallbackSampleRateHz_;
            }

            bool crcFailed = false;
            std::uint32_t frameSeq = 0;
            const bool pushed = ring_.tryPushInPlace([&](DecodedWaveFrame& slot) {
                if(!decodeWaveFrame(rawBuf.data(), totalBytes, fbVolts, fbTimebase, fbRate, slot)) {
                    crcFailed = slot.crcChecked && !slot.crcValid;
                    return false;
                }
                slot.receiveTimestampNs = steadyNowNs();
                slot.connectionEpoch = dataEpoch;
                frameSeq = slot.header.seq;
                return true;
            });

            ++windowFrames;
            windowBytes += totalBytes;

            const auto now = std::chrono::steady_clock::now();
            const double dtSec = std::chrono::duration<double>(now - windowStart).count();

            std::lock_guard<std::mutex> lock(statsMutex_);
            stats_.rxBytes += totalBytes;
            if(crcFailed) {
                ++stats_.crcErrors;
            }
            else if(pushed) {
                ++stats_.rxFrames;
                if(haveSeq && frameSeq != expectedSeq) {
                    ++stats_.seqGaps;
                }
                haveSeq = true;
                expectedSeq = frameSeq + 1U;
            }
            else {
                ++stats_.droppedFrames;
            }
            if(dtSec >= 0.5) {
                stats_.measuredFps = static_cast<double>(windowFrames) / dtSec;
                stats_.measuredMbps = (static_cast<double>(windowBytes) * 8.0) / (dtSec * 1e6);
                windowStart = now;
                windowFrames = 0;
                windowBytes = 0;
            }
        }

        {
            std::lock_guard<std::mutex> lock(sockMutex_);
            if(dataSock_ == dataSock) {
                closeNativeSocket(dataSock_);
                dataSock_ = -1;
            }
            else {
                closeNativeSocket(dataSock);
            }
        }
    }
}

} // namespace freescope::pc_host
