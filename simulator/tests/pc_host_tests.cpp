#include "pc_host/frame_recorder.hpp"
#include "pc_host/mock_usb_transport.hpp"
#include "pc_host/spsc_ring.hpp"
#include "pc_host/tcp_debug_transport.hpp"
#include "pc_host/usb3_transport.hpp"
#include "pc_host/wave_protocol.hpp"
#include "scope_model.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#define CHECK(cond)                                                               \
    do {                                                                          \
        if(!(cond)) {                                                             \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                         \
        }                                                                         \
    } while(0)

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

/* Minimal storage stubs for headless test linking with core_storage.cpp. */
namespace freescope::platform {
std::size_t readStorage(std::uint8_t*, std::size_t) { return 0; }
bool writeStorage(const std::uint8_t*, std::size_t) { return false; }
} // namespace freescope::platform

using namespace freescope;
using namespace freescope::pc_host;

namespace {

void testWaveProtocol()
{
    const std::uint8_t vec[] = "123456789";
    CHECK(ieeeCrc32(vec, 9) == 0xCBF43926U);

    /* 1) V1 (32 B header) + int8 payload */
    constexpr std::size_t kPts = 128;
    std::vector<std::uint8_t> v1Buf(kWaveV1HeaderBytes + 2 * kPts);
    for(std::size_t i = 0; i < kPts; ++i) {
        v1Buf[kWaveV1HeaderBytes + i] = static_cast<std::uint8_t>(static_cast<std::int8_t>(
            std::lround(80.0 * std::sin(2.0 * 3.1415926535 * static_cast<double>(i) / 32.0))));
        v1Buf[kWaveV1HeaderBytes + kPts + i] = static_cast<std::uint8_t>(static_cast<std::int8_t>(
            (i % 32 < 16) ? 64 : -64));
    }
    WaveHeader h1{};
    h1.magic = kWaveMagic;
    h1.version = kWaveV1Version;
    h1.headerBytes = kWaveV1HeaderBytes;
    h1.seq = 7;
    h1.timestampUs = 123456;
    h1.channelMask = 0x03;
    h1.sampleFormat = 0;
    h1.flags = kWaveFlagTriggered | kWaveFlagCrcValid;
    h1.pointCount = kPts;
    h1.payloadBytes = 2 * kPts;
    h1.payloadCrc32 = ieeeCrc32(v1Buf.data() + kWaveV1HeaderBytes, h1.payloadBytes);
    CHECK(packWaveHeaderV1(h1, v1Buf.data(), v1Buf.size()) == kWaveV1HeaderBytes);

    DecodedWaveFrame decoded{};
    const std::array<double, 4> fbVolts{{0.2, 0.5, 0.2, 0.2}};
    CHECK(decodeWaveFrame(v1Buf.data(), v1Buf.size(), fbVolts, 1e-6, 100e6, decoded));
    CHECK(!decoded.hasMetaV2);
    CHECK(decoded.crcChecked && decoded.crcValid);
    CHECK(decoded.header.seq == 7);
    CHECK(decoded.channelPresent[0] && decoded.channelPresent[1] && !decoded.channelPresent[2]);
    CHECK(decoded.pointsPerChannel == kPts);
    CHECK(decoded.measurements[0].peakToPeakVolts > 0.5);
    CHECK(decoded.measurements[0].frequencyHz > 0.0);

    /* Corrupt 1 payload byte -> CRC check must fail cleanly */
    v1Buf[kWaveV1HeaderBytes + 10] ^= 0x55U;
    CHECK(!decodeWaveFrame(v1Buf.data(), v1Buf.size(), fbVolts, 1e-6, 100e6, decoded));
    CHECK(decoded.crcChecked && !decoded.crcValid);

    /* 2) V2 (96 B header) round-trip with exact microvolt scaling */
    std::vector<std::uint8_t> v2Buf(kWaveV2HeaderBytes + kPts);
    for(std::size_t i = 0; i < kPts; ++i) {
        v2Buf[kWaveV2HeaderBytes + i] = static_cast<std::uint8_t>(static_cast<std::int8_t>(
            std::lround(100.0 * std::sin(2.0 * 3.1415926535 * static_cast<double>(i) / 32.0))));
    }
    WaveHeader h2{};
    h2.magic = kWaveMagic;
    h2.version = kWaveV2Version;
    h2.headerBytes = kWaveV2HeaderBytes;
    h2.seq = 42;
    h2.timestampUs = 999000;
    h2.channelMask = 0x01;
    h2.sampleFormat = 0;
    h2.flags = kWaveFlagTriggered | kWaveFlagCrcValid;
    h2.pointCount = kPts;
    h2.payloadBytes = kPts;
    h2.payloadCrc32 = ieeeCrc32(v2Buf.data() + kWaveV2HeaderBytes, h2.payloadBytes);

    WaveMetaV2 meta{};
    meta.sampleRateHz = 250000000ULL;
    meta.triggerOffsetPs = -500000;
    meta.timebaseNsDiv = 500;
    meta.trigLevelUv = -125000;
    meta.acqMode = 1;
    meta.trigSource = 0;
    meta.trigEdge = 1;
    meta.voltsPerDivUv = {500000, 200000, 100000, 1000000};
    meta.offsetUv = {25000, 0, -10000, 0};
    CHECK(packWaveHeaderV2(h2, meta, v2Buf.data(), v2Buf.size()) == kWaveV2HeaderBytes);

    CHECK(decodeWaveFrame(v2Buf.data(), v2Buf.size(), fbVolts, 1e-6, 100e6, decoded));
    CHECK(decoded.hasMetaV2);
    CHECK(decoded.meta.sampleRateHz == 250000000ULL);
    CHECK(decoded.meta.timebaseNsDiv == 500U);
    CHECK(decoded.meta.trigLevelUv == -125000);
    CHECK(decoded.meta.voltsPerDivUv[0] == 500000U);
    CHECK(std::abs(decoded.offsetVolts[0] - 0.025) < 1e-9);

    /* 3) Zynq N2 STATE? JSON parsing */
    RemoteScopeState rs{};
    const std::string_view sampleJson =
        "{\"acq\":\"RUN\",\"rate\":100000000,\"depth\":1024,\"tb_ns\":2000,\"mask\":5,"
        "\"trig_src\":2,\"trig_mv\":-250,\"trig_edge\":\"FALL\",\"crc\":1,"
        "\"ch\":[{\"on\":1,\"mv\":500,\"off\":100},{\"on\":0,\"mv\":200,\"off\":0},"
        "{\"on\":1,\"mv\":100,\"off\":-50},{\"on\":0,\"mv\":1000,\"off\":0}]}";
    CHECK(parseStateJson(sampleJson, rs));
    CHECK(rs.valid && rs.acqMode == 1 && rs.sampleRateHz == 100000000ULL);
    CHECK(rs.depthPoints == 1024U && rs.timebaseNsDiv == 2000U && rs.channelMask == 5U);
    CHECK(rs.trigSource == 1U && rs.trigLevelMv == -250 && !rs.trigRising && rs.crcEnabled);
    CHECK(rs.channels[0].enabled && rs.channels[0].voltsPerDivMv == 500U && rs.channels[0].offsetMv == 100);
    CHECK(!rs.channels[1].enabled && rs.channels[2].enabled && rs.channels[2].offsetMv == -50);

    /* 4) Zynq AMP STATE? JSON parsing (booleans + coupling/invert/probe + BOTH slope) */
    RemoteScopeState ampRs{};
    const std::string_view ampJson =
        "{\"tb_ns\":500,\"acq\":\"RUN\",\"trig_src\":3,\"trig_edge\":\"BOTH\",\"trig_mv\":3000,"
        "\"ch\":[{\"on\":true,\"mv\":2000,\"off\":150,\"c\":1,\"inv\":1,\"p\":10},"
        "{\"on\":false,\"mv\":200,\"off\":0,\"c\":2,\"inv\":0,\"p\":1},"
        "{\"on\":true,\"mv\":500,\"off\":-50,\"c\":0,\"inv\":0,\"p\":100},"
        "{\"on\":true,\"mv\":200,\"off\":0,\"c\":0,\"inv\":0,\"p\":1}]}";
    CHECK(parseStateJson(ampJson, ampRs));
    CHECK(ampRs.valid && ampRs.acqMode == 1 && ampRs.timebaseNsDiv == 500U);
    CHECK(ampRs.trigSource == 2U && ampRs.trigLevelMv == 3000 && ampRs.trigEdge == 2U);
    CHECK(ampRs.channels[0].enabled && ampRs.channels[0].voltsPerDivMv == 2000U &&
          ampRs.channels[0].offsetMv == 150 && ampRs.channels[0].coupling == 1U &&
          ampRs.channels[0].invert && ampRs.channels[0].probeRatio == 10U);
    CHECK(!ampRs.channels[1].enabled && ampRs.channels[1].coupling == 2U);
    CHECK(ampRs.channels[2].enabled && ampRs.channels[2].probeRatio == 100U);
}

void testSpscRing()
{
    SpscRing<int, 8> ring;
    for(int i = 1; i <= 6; ++i) {
        CHECK(ring.tryPushInPlace([i](int& slot) {
            slot = i;
            return true;
        }));
    }
    int latest = 0;
    std::uint64_t skipped = 0;
    CHECK(ring.popLatest(latest, skipped));
    CHECK(latest == 6);
    CHECK(skipped == 5);
    CHECK(!ring.tryPop(latest));
}

void testMockTransportRecorderAndModelIngest()
{
    TransportConfig cfg{};
    cfg.mode = DeviceMode::Mock;
    cfg.streamFps = 60;
    cfg.streamDepth = 512;
    cfg.crcEnabled = true;

    MockUsbTransport mock(cfg);
    FrameRecorder recorder;
    const std::string recPath = "pc_host_test_capture.fsw";
    CHECK(recorder.start(recPath));
    mock.setRecorder(&recorder);
    CHECK(mock.start());

    std::string resp;
    CHECK(mock.sendCommandSync("*IDN?", resp));
    CHECK(resp.find("Freescope") != std::string::npos);
    CHECK(mock.sendCommandSync("CH1:SCALE 500", resp) && resp == "OK");
    CHECK(mock.sendCommandSync("TIM:SCALE 2000", resp) && resp == "OK");
    CHECK(mock.sendCommandSync("TRIG:LEVEL -120", resp) && resp == "OK");
    CHECK(mock.sendCommandSync("TRIG:EDGE FALL", resp) && resp == "OK");
    CHECK(mock.sendCommandSync("STATE?", resp));
    RemoteScopeState rs{};
    CHECK(parseStateJson(resp, rs));
    CHECK(rs.channels[0].voltsPerDivMv == 500U && rs.timebaseNsDiv == 2000U &&
           rs.trigLevelMv == -120 && !rs.trigRising);

    auto frame = std::make_unique<DecodedWaveFrame>();
    std::uint64_t skipped = 0;
    bool gotFrame = false;
    for(int attempt = 0; attempt < 100 && !gotFrame; ++attempt) {
        gotFrame = mock.popLatestFrame(*frame, skipped);
        if(!gotFrame) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(gotFrame);
    CHECK(frame->hasMetaV2 && frame->crcChecked && frame->crcValid);

    ScopeModel model;
    ExternalCaptureView ext{};
    ext.channelCount = kChannelCount;
    ext.triggerTimeSeconds = frame->triggerTimeSeconds;
    ext.revision = 1;
    ext.adcSampleRateHz = frame->adcSampleRateHz;
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        ext.channels[ch].samples = frame->samplesQ88[ch].data();
        ext.channels[ch].sampleCount = frame->pointsPerChannel;
        ext.channels[ch].sampleRateHz = frame->effectiveSampleRateHz;
        ext.channels[ch].voltsPerCode = frame->voltsPerCode[ch];
        ext.channels[ch].offsetVolts = frame->offsetVolts[ch];
        ext.channels[ch].measurements = frame->measurements[ch];
    }
    CHECK(model.ingestExternalCapture(ext));
    CHECK(model.externalCapture() != nullptr);
    CHECK(std::abs(frame->adcSampleRateHz - 100.0e6) < 1.0);
    CHECK(model.statusHeader().sampleRate == "100 MSa/s");
    const double fAt2us = model.rawMeasurements(0).frequencyHz;
    CHECK(std::abs(fAt2us - 500000.0) < 15000.0);

    /* Switching Mock timebase from 2 us/div to 5 us/div must NOT distort the physical 500 kHz frequency! */
    CHECK(mock.sendCommandSync("TIM:SCALE 5000", resp) && resp == "OK");
    gotFrame = false;
    for(int attempt = 0; attempt < 100 && !gotFrame; ++attempt) {
        if(mock.popLatestFrame(*frame, skipped) && frame->meta.timebaseNsDiv == 5000U) {
            gotFrame = true;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    CHECK(gotFrame);
    ext.revision = 2;
    ext.triggerTimeSeconds = frame->triggerTimeSeconds;
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        ext.channels[ch].samples = frame->samplesQ88[ch].data();
        ext.channels[ch].sampleCount = frame->pointsPerChannel;
        ext.channels[ch].sampleRateHz = frame->effectiveSampleRateHz;
        ext.channels[ch].voltsPerCode = frame->voltsPerCode[ch];
        ext.channels[ch].offsetVolts = frame->offsetVolts[ch];
        ext.channels[ch].measurements = frame->measurements[ch];
    }
    CHECK(model.ingestExternalCapture(ext));
    const double fAt5us = model.rawMeasurements(0).frequencyHz;
    CHECK(std::abs(fAt5us - 500000.0) < 15000.0);

    mock.stop();
    recorder.stop();
    CHECK(recorder.framesWritten() >= 1);

    /* Verify recorded raw .fsw file begins with a valid v2 wave header. */
    std::ifstream ifs(recPath, std::ios::binary);
    CHECK(ifs.good());
    std::vector<std::uint8_t> raw((std::istreambuf_iterator<char>(ifs)), {});
    ifs.close();
    std::remove(recPath.c_str());

    WaveHeader fileHdr{};
    WaveMetaV2 fileMeta{};
    bool isV2 = false;
    CHECK(parseWaveHeader(raw.data(), raw.size(), fileHdr, fileMeta, isV2));
    CHECK(isV2 && fileHdr.pointCount == 512U);
}

void testTcpLoopbackTransport()
{
#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    using SockT = SOCKET;
    constexpr SockT kBad = INVALID_SOCKET;
    auto closeS = [](SockT s) { if(s != INVALID_SOCKET) ::closesocket(s); };
#else
    using SockT = int;
    constexpr SockT kBad = -1;
    auto closeS = [](SockT s) { if(s >= 0) ::close(s); };
#endif

    auto bindLoopback = [&](std::uint16_t& outPort) -> SockT {
        SockT s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        CHECK(s != kBad);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        CHECK(::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        socklen_t len = sizeof(addr);
        CHECK(::getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
        outPort = ntohs(addr.sin_port);
        CHECK(::listen(s, 2) == 0);
        return s;
    };

    std::uint16_t ctrlPort = 0;
    std::uint16_t dataPort = 0;
    SockT ctrlListen = bindLoopback(ctrlPort);
    SockT dataListen = bindLoopback(dataPort);

    std::atomic<bool> stopServer{false};
    std::atomic<bool> sawControlCmd{false};
    std::atomic<bool> sawStreamStop{false};

    std::thread ctrlServer([&] {
        SockT c = ::accept(ctrlListen, nullptr, nullptr);
        if(c == kBad) return;
        std::string buf;
        char ch = 0;
        while(!stopServer.load()) {
            const auto n = ::recv(c, &ch, 1, 0);
            if(n <= 0) break;
            if(ch == '\r') continue;
            if(ch != '\n') {
                buf.push_back(ch);
                continue;
            }
            std::string reply = "OK\n";
            if(buf == "*IDN?") {
                reply = "Freescope,Z7020-NetBase,0001,v0.2-web\n";
            }
            else if(buf == "STATE?") {
                reply = "{\"acq\":\"RUN\",\"rate\":100000000,\"depth\":256,\"tb_ns\":1000,"
                        "\"mask\":15,\"trig_src\":1,\"trig_mv\":0,\"trig_edge\":\"RISE\",\"crc\":1,"
                        "\"ch\":[{\"on\":1,\"mv\":200,\"off\":0},{\"on\":1,\"mv\":200,\"off\":0},"
                        "{\"on\":1,\"mv\":200,\"off\":0},{\"on\":1,\"mv\":200,\"off\":0}]}\n";
            }
            else if(buf == "CH2:SCALE 500") {
                sawControlCmd.store(true);
            }
            else if(buf == "STREAM:STOP") {
                sawStreamStop.store(true);
            }
            ::send(c, reply.data(), static_cast<int>(reply.size()), 0);
            buf.clear();
        }
        closeS(c);
    });

    std::thread dataServer([&] {
        SockT d = ::accept(dataListen, nullptr, nullptr);
        if(d == kBad) return;
        /* Send 3 garbage bytes first to verify magic resynchronization, then 4 v1 frames + 4 v2 frames! */
        const std::uint8_t noise[3] = {0xDE, 0xAD, 0xBE};
        ::send(d, reinterpret_cast<const char*>(noise), 3, 0);

        constexpr std::size_t kPts = 256;
        for(std::uint32_t seq = 0; seq < 8 && !stopServer.load(); ++seq) {
            const bool sendV2 = (seq >= 4);
            const std::size_t hdrBytes = sendV2 ? kWaveV2HeaderBytes : kWaveV1HeaderBytes;
            std::vector<std::uint8_t> pkt(hdrBytes + 4 * kPts);
            for(std::size_t ch = 0; ch < 4; ++ch) {
                for(std::size_t i = 0; i < kPts; ++i) {
                    pkt[hdrBytes + ch * kPts + i] = static_cast<std::uint8_t>(static_cast<std::int8_t>(
                        std::lround(75.0 * std::sin(2.0 * 3.1415926535 * static_cast<double>(i + seq * 4) / 64.0))));
                }
            }
            WaveHeader h{};
            h.magic = kWaveMagic;
            h.version = sendV2 ? kWaveV2Version : kWaveV1Version;
            h.headerBytes = static_cast<std::uint16_t>(hdrBytes);
            h.seq = seq;
            h.timestampUs = seq * 16000U;
            h.channelMask = 0x0F;
            h.sampleFormat = 0;
            h.flags = kWaveFlagTriggered | kWaveFlagCrcValid;
            h.pointCount = kPts;
            h.payloadBytes = 4 * kPts;
            h.payloadCrc32 = ieeeCrc32(pkt.data() + hdrBytes, h.payloadBytes);
            if(sendV2) {
                WaveMetaV2 m{};
                m.sampleRateHz = 100000000ULL;
                m.timebaseNsDiv = 1000;
                m.acqMode = 1;
                m.voltsPerDivUv = {200000, 500000, 200000, 200000};
                packWaveHeaderV2(h, m, pkt.data(), pkt.size());
            }
            else {
                packWaveHeaderV1(h, pkt.data(), pkt.size());
            }
            ::send(d, reinterpret_cast<const char*>(pkt.data()), static_cast<int>(pkt.size()), 0);
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        while(!stopServer.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        closeS(d);
    });

    TransportConfig cfg{};
    cfg.mode = DeviceMode::Tcp;
    cfg.host = "127.0.0.1";
    cfg.ctrlPort = ctrlPort;
    cfg.dataPort = dataPort;
    cfg.streamFps = 60;
    cfg.streamDepth = 256;
    cfg.crcEnabled = true;

    TcpDebugTransport tcp(cfg);
    CHECK(tcp.start());

    /* Wait until connected and frames received */
    auto frame = std::make_unique<DecodedWaveFrame>();
    std::uint64_t skipped = 0;
    int gotCount = 0;
    bool sawV2 = false;
    for(int attempt = 0; attempt < 200 && !sawV2; ++attempt) {
        if(tcp.popLatestFrame(*frame, skipped)) {
            ++gotCount;
            if(frame->hasMetaV2) sawV2 = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    CHECK(gotCount >= 1);
    CHECK(sawV2);

    std::string reply;
    CHECK(tcp.sendCommandSync("CH2:SCALE 500", reply, 1500) && reply == "OK");
    CHECK(sawControlCmd.load());

    const TransportStats st = tcp.stats();
    CHECK(st.state == TransportState::Connected);
    CHECK(st.deviceIdn == "Freescope,Z7020-NetBase,0001,v0.2-web");
    CHECK(st.crcErrors == 0 && st.seqGaps == 0);
    CHECK(st.remoteState.valid && st.remoteState.depthPoints == 256U);

    tcp.stop();
    CHECK(sawStreamStop.load());
    stopServer.store(true);
    closeS(ctrlListen);
    closeS(dataListen);
    if(ctrlServer.joinable()) ctrlServer.join();
    if(dataServer.joinable()) dataServer.join();
#ifdef _WIN32
    WSACleanup();
#endif
}

void testUsb3Reserved()
{
    TransportConfig cfg{};
    cfg.mode = DeviceMode::Usb3;
    auto transport = createTransport(cfg);
    CHECK(transport != nullptr);
    CHECK(!transport->start());
    CHECK(transport->state() == TransportState::Unavailable);
    const TransportStats st = transport->stats();
    CHECK(st.modeLabel == "USB3");
    CHECK(st.endpoint.find("1A86:5537") != std::string::npos);
    std::string resp;
    CHECK(!transport->sendCommandSync("*IDN?", resp));
    transport->stop();
}

void testUsb3V3TlvProtocolAndForwardCompat()
{
    constexpr std::size_t kPts = 256;
    WaveHeader h{};
    h.magic = kWaveMagic;
    h.version = kWaveV3Version;
    h.seq = 123;
    h.timestampUs = 555000;
    h.channelMask = 0x03;
    h.sampleFormat = 1; /* int16 Q8.8 */
    h.flags = kWaveFlagTriggered | kWaveFlagCrcValid;
    h.pointCount = kPts;
    h.payloadBytes = static_cast<std::uint32_t>(2 * kPts * sizeof(std::int16_t));

    WaveMetaV2 m2{};
    m2.sampleRateHz = 250000000ULL;
    m2.triggerOffsetPs = -100000;
    m2.timebaseNsDiv = 1000;
    m2.voltsPerDivUv = {{200000U, 500000U, 200000U, 200000U}};
    m2.offsetUv = {{10000, -25000, 0, 0}};

    WaveMetaV3Tlv tlv{};
    tlv.hasChSampleRate = true;
    tlv.chSampleRateHz = {{250000000ULL, 250000000ULL, 0ULL, 0ULL}};
    tlv.hasChVoltsPerCode = true;
    tlv.chVoltsPerCodeNv = {{8125000ULL, 20250000ULL, 8000000ULL, 8000000ULL}};
    tlv.hasChOffsetUv = true;
    tlv.chOffsetUv = {{12345, -54321, 0, 0}};
    tlv.hasTriggerOffsetPs = true;
    tlv.triggerOffsetPs = -333333;
    tlv.hasAcqSubMode = true;
    tlv.acqSubMode = 2U; /* HighRes */
    tlv.avgCount = 8U;

    std::vector<std::uint8_t> buf(kWaveV3MaxHeaderBytes + h.payloadBytes, 0U);
    const std::size_t hdrBytes = packWaveHeaderV3(h, m2, tlv, true, buf.data(), buf.size());
    CHECK(hdrBytes > kWaveV2HeaderBytes && hdrBytes <= kWaveV3MaxHeaderBytes);

    /* Fill payload & finalize payload CRC + header CRC */
    for(std::size_t i = 0; i < 2 * kPts; ++i) {
        const auto q = static_cast<std::int16_t>((i % 32 < 16) ? 10240 : -10240);
        buf[hdrBytes + i * 2U] = static_cast<std::uint8_t>(static_cast<std::uint16_t>(q) & 0xFFU);
        buf[hdrBytes + i * 2U + 1U] = static_cast<std::uint8_t>((static_cast<std::uint16_t>(q) >> 8U) & 0xFFU);
    }
    h.payloadCrc32 = ieeeCrc32(buf.data() + hdrBytes, h.payloadBytes);
    CHECK(packWaveHeaderV3(h, m2, tlv, true, buf.data(), buf.size()) == hdrBytes);

    DecodedWaveFrame dec{};
    const std::array<double, 4> fb{{0.2, 0.2, 0.2, 0.2}};
    CHECK(decodeWaveFrame(buf.data(), hdrBytes + h.payloadBytes, fb, 1e-6, 100e6, dec));
    CHECK(dec.hasMetaV2 && dec.hasMetaV3);
    CHECK(dec.metaV3.headerCrcChecked && dec.metaV3.headerCrcValid);
    CHECK(dec.metaV3.acqSubMode == 2U && dec.metaV3.avgCount == 8U);
    CHECK(std::fabs(dec.voltsPerCode[0] - 0.008125) < 1e-9);
    CHECK(std::fabs(dec.offsetVolts[0] - 0.012345) < 1e-9);
    CHECK(std::fabs(dec.offsetVolts[1] - (-0.054321)) < 1e-9);

    /* Corrupt 1 byte inside v3 TLV header -> header CRC check must reject frame! */
    buf[kWaveV2HeaderBytes + 6U] ^= 0x01U;
    DecodedWaveFrame bad{};
    CHECK(!decodeWaveFrame(buf.data(), hdrBytes + h.payloadBytes, fb, 1e-6, 100e6, bad));
    CHECK(bad.crcChecked && !bad.crcValid);
}

void testUsb3VirtualDeviceStreamFaultsHotplugAnd10MptsResume()
{
    auto vdev = std::make_shared<VirtualCh32Device>(120, 512, true);
    TransportConfig cfg{};
    cfg.mode = DeviceMode::Usb3;
    cfg.host = "virtual://ch32-v3";
    cfg.streamFps = 120;
    cfg.streamDepth = 512;
    cfg.crcEnabled = true;

    Usb3Transport usb3(cfg, vdev);
    FrameRecorder recorder;
    const std::string recPath = "pc_host_usb3_test.fsw";
    CHECK(recorder.start(recPath));
    usb3.setRecorder(&recorder);
    CHECK(usb3.start());

    std::string idn;
    CHECK(usb3.sendCommandSync("*IDN?", idn) && idn.find("CH32H417-VirtualUSB3") != std::string::npos);

    /* Wait for live v3 TLV frames + ingest into ScopeModel */
    auto frame = std::make_unique<DecodedWaveFrame>();
    std::uint64_t skipped = 0;
    bool gotV3 = false;
    for(int attempt = 0; attempt < 150 && !gotV3; ++attempt) {
        if(usb3.popLatestFrame(*frame, skipped) && frame->hasMetaV3) {
            gotV3 = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(gotV3);
    CHECK(frame->metaV3.headerCrcValid && frame->metaV3.acqSubMode == 2U);

    ScopeModel model;
    ExternalCaptureView ext{};
    ext.channelCount = kChannelCount;
    ext.triggerTimeSeconds = frame->triggerTimeSeconds;
    ext.revision = 1;
    ext.adcSampleRateHz = frame->adcSampleRateHz;
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        ext.channels[ch].samples = frame->samplesQ88[ch].data();
        ext.channels[ch].sampleCount = frame->pointsPerChannel;
        ext.channels[ch].sampleRateHz = frame->effectiveSampleRateHz;
        ext.channels[ch].voltsPerCode = frame->voltsPerCode[ch];
        ext.channels[ch].offsetVolts = frame->offsetVolts[ch];
        ext.channels[ch].measurements = frame->measurements[ch];
    }
    CHECK(model.ingestExternalCapture(ext));
    CHECK(model.externalCapture() != nullptr);
    CHECK(std::abs(frame->adcSampleRateHz - 250.0e6) < 1.0);
    CHECK(model.statusHeader().sampleRate == "250 MSa/s");

    /* Inject faults: drop + seq jump + CRC corruption + slow consumer overflow */
    vdev->injectDropNextFrame();
    vdev->injectCrcCorruptNextFrame();
    vdev->injectSeqJumpOnce(4);
    std::this_thread::sleep_for(std::chrono::milliseconds(180)); /* Let ring fill -> slow-consumer drops */

    /* Simulate hot-unplug -> Reconnecting -> replug -> Connected recovery */
    vdev->setAttached(false);
    bool sawReconnect = false;
    for(int i = 0; i < 80; ++i) {
        if(usb3.state() == TransportState::Reconnecting) {
            sawReconnect = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(sawReconnect);

    vdev->setAttached(true);
    bool sawRecovered = false;
    for(int i = 0; i < 80; ++i) {
        if(usb3.state() == TransportState::Connected) {
            sawRecovered = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(sawRecovered);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));

    const TransportStats st = usb3.stats();
    CHECK(st.rxFrames >= 10U);
    CHECK(st.crcErrors >= 1U);
    CHECK(st.seqGaps >= 1U);
    CHECK(st.droppedFrames >= 1U);

    usb3.stop();
    recorder.stop();
    CHECK(recorder.framesWritten() >= 10U);
    std::remove(recPath.c_str());

    /* 10 Mpts (10,000,000 points, 20 MiB Q8.8) deep memory export with:
     * 1) injected chunk CRC error (auto-retried)
     * 2) injected hot-unplug at 4,000,000 points
     * 3) replug + seamless resumable continuation from 4,000,000 -> 10,000,000
     * 4) full 10 Mpts IEEE CRC32 match + binary/CSV export verification! */
    CHECK(vdev->open());
    vdev->injectDeepChunkCrcCorruptOnce();
    vdev->injectDeepDisconnectAtOffset(4000000U);

    DeepExportRequest dreq{};
    dreq.transferId = 99U;
    dreq.channelMask = 0x01U;
    dreq.sampleFormat = 1U;
    dreq.startPoint = 0U;
    dreq.totalPoints = 10000000U;
    dreq.chunkPoints = 65536U;

    const std::string binPath = "pc_host_10mpts_test.bin";
    const std::string csvPath = "pc_host_10mpts_test.csv";
    DeepExportResult part1 = usb3.exportDeepMemory(dreq, nullptr, binPath, csvPath);
    CHECK(part1.interrupted && !part1.completed);
    CHECK(part1.verifiedPoints >= 3932160U && part1.verifiedPoints < 10000000U);
    CHECK(part1.crcRetries >= 1U);

    /* Re-attach device and resume strictly from breakpoint! */
    vdev->setAttached(true);
    CHECK(vdev->open());
    DeepExportResult finalRes = usb3.exportDeepMemory(dreq, &part1, binPath, csvPath);
    CHECK(finalRes.completed && !finalRes.interrupted && !finalRes.ioError);
    CHECK(finalRes.verifiedPoints == 10000000U);
    CHECK(finalRes.totalBytes == 20000000ULL);
    CHECK(finalRes.csvRowsWritten == 1024U);
    CHECK(finalRes.crcMatched && finalRes.runningCrc32 == finalRes.expectedTotalCrc32);
    CHECK(finalRes.loopbackMiBps > 0.0);

    std::ifstream binIfs(binPath, std::ios::binary | std::ios::ate);
    CHECK(binIfs.good() && static_cast<std::uint64_t>(binIfs.tellg()) == 20000000ULL);
    binIfs.close();
    std::ifstream csvIfs(csvPath);
    CHECK(csvIfs.good());
    std::string headerLine;
    std::getline(csvIfs, headerLine);
    CHECK(headerLine == "index,ch0_q88");
    csvIfs.close();
    std::remove(binPath.c_str());
    std::remove(csvPath.c_str());

    /* Verify CSV resume continuity across an interruption (128 pts total, cut at 64, 128 CSV rows) */
    {
        DeepExportRequest csvReq = dreq;
        csvReq.transferId = 100U;
        csvReq.totalPoints = 128U;
        csvReq.chunkPoints = 64U;
        const std::string cPath = "pc_host_csv_resume_test.csv";
        vdev->injectDeepDisconnectAtOffset(64U);
        DeepExportResult c1 = usb3.exportDeepMemory(csvReq, nullptr, "", cPath, 128U);
        CHECK(c1.interrupted && !c1.completed && c1.verifiedPoints == 64U && c1.csvRowsWritten == 64U);
        vdev->setAttached(true);
        CHECK(vdev->open());
        DeepExportResult c2 = usb3.exportDeepMemory(csvReq, &c1, "", cPath, 128U);
        CHECK(c2.completed && !c2.ioError && c2.crcMatched && c2.csvRowsWritten == 128U);
        std::ifstream cf(cPath);
        std::size_t lineCount = 0;
        std::string line;
        while(std::getline(cf, line)) ++lineCount;
        cf.close();
        std::remove(cPath.c_str());
        CHECK(lineCount == 129U); /* 1 header + 128 contiguous data rows */
    }

    /* Verify unwritable output path reports ioError and NEVER reports completed/crcMatched! */
    DeepExportRequest badPathReq = dreq;
    badPathReq.totalPoints = 65536U;
    DeepExportResult badRes = usb3.exportDeepMemory(badPathReq, nullptr, "nonexistent_dir_xyz/out.bin", "");
    CHECK(badRes.ioError && !badRes.completed && !badRes.crcMatched);

    /* Verify cooperative cancelFlag interrupts cleanly before first chunk */
    {
        std::atomic<bool> cancelNow{true};
        DeepExportRequest cReq = dreq;
        cReq.totalPoints = 262144U;
        DeepExportResult canceled = usb3.exportDeepMemory(cReq, nullptr, "", "", 0U, &cancelNow);
        CHECK(canceled.interrupted && !canceled.completed && canceled.verifiedPoints == 0U);
    }

    /* Verify virtual backend helpers used by HostController USB3 UI controls */
    CHECK(usb3.isVirtualBackend());
    CHECK(usb3.setVirtualAttached(false));
    CHECK(!vdev->isAttached());
    CHECK(usb3.setVirtualAttached(true));
    CHECK(vdev->isAttached());

    std::printf("USB3 virtual 10 Mpts resumable export PASSED: 20,000,000 B, CRC=0x%08X, "
                "retries=%u, in-process loopback ceiling=%.1f MiB/s (NOT physical USB3 speed).\n",
                finalRes.runningCrc32, finalRes.crcRetries, finalRes.loopbackMiBps);
}

} // namespace

int main()
{
    static_assert(sizeof(ScopeModel) < 65536, "ScopeModel must remain under 64 KiB embedded budget");
    testWaveProtocol();
    testSpscRing();
    testMockTransportRecorderAndModelIngest();
    testTcpLoopbackTransport();
    testUsb3Reserved();
    testUsb3V3TlvProtocolAndForwardCompat();
    testUsb3VirtualDeviceStreamFaultsHotplugAnd10MptsResume();
    /* Verify extended AMP STATE? JSON parsing (rate + bidirectional UI fields + truncation rejection). */
    {
        RemoteScopeState ext{};
        const std::string ampJson =
            "{\"tb_ns\":2000,\"rate\":250000000,\"hpos\":-1250,\"mdepth\":3,\"atype\":2,\"ttype\":1,"
            "\"xy\":1,\"ref\":1,\"rval\":1,\"rgen\":7,\"rch\":1,\"rsrc\":4,\"math\":1,\"mop\":2,\"lang\":1,"
            "\"acq\":\"RUN\",\"trig_src\":2,\"trig_edge\":\"FALL\",\"trig_mv\":150,\"pers\":2,\"style\":0,\"int\":75,"
            "\"ch\":[{\"on\":true,\"mv\":5000000,\"off\":3500000,\"c\":1,\"inv\":1,\"p\":1000},"
            "{\"on\":true,\"mv\":500,\"off\":-50,\"c\":0,\"inv\":0,\"p\":1},"
            "{\"on\":false,\"mv\":200,\"off\":0,\"c\":0,\"inv\":0,\"p\":1},"
            "{\"on\":false,\"mv\":200,\"off\":0,\"c\":0,\"inv\":0,\"p\":1}]}";
        CHECK(parseStateJson(ampJson, ext));
        CHECK(ext.valid && ext.hasExtended);
        CHECK(ext.sampleRateHz == 250000000ULL);
        CHECK(ext.timebaseNsDiv == 2000U);
        CHECK(ext.hposMilliDivs == -1250);
        CHECK(ext.memoryDepth == 3U && ext.acqType == 2U && ext.trigType == 1U);
        CHECK(ext.persistence == 2U && ext.traceStyle == 0U && ext.intensity == 75);
        CHECK(ext.xyMode && ext.refEnabled && ext.refValid && ext.refGen == 7U &&
              ext.refChannel == 1U && ext.refSource == 4U &&
              ext.mathEnabled && ext.mathOp == 2U && ext.chinese);
        CHECK(ext.channels[0].enabled && ext.channels[0].coupling == 1U && ext.channels[0].invert &&
              ext.channels[0].probeRatio == 1000U && ext.channels[0].voltsPerDivMv == 5000000U &&
              ext.channels[0].offsetMv == 3500000);
        RemoteScopeState trunc{};
        CHECK(!parseStateJson(ampJson.substr(0, ampJson.size() - 5), trunc));
    }

    /* Verify REF? snapshot export -> wire format -> parseRefLine -> import into Math-OFF model. */
    {
        ScopeModel srcModel;
        srcModel.configureMath(true, MathOperation::Add, 0, 1);
        srcModel.captureRefWaveform(kChannelCount);
        CHECK(srcModel.refValid() && srcModel.refChannel() == kChannelCount);
        ScopeModel::RefWaveformExport exp{};
        CHECK(srcModel.exportRefWaveform(exp));
        std::uint64_t vsB = 0, t0B = 0, spB = 0;
        std::uint32_t vdB = 0, sdB = 0;
        std::memcpy(&vsB, &exp.voltageScale, 8);
        std::memcpy(&t0B, &exp.startTime, 8);
        std::memcpy(&spB, &exp.spanSeconds, 8);
        std::memcpy(&vdB, &exp.voltsPerDiv, 4);
        std::memcpy(&sdB, &exp.secPerDiv, 4);
        char line[1024]{};
        const std::uint32_t refGen = srcModel.refGeneration();
        int n = std::snprintf(line, sizeof(line), "R %u %u %u %08lX %016llX %016llX %016llX %08lX %08lX ",
                              static_cast<unsigned>(exp.channel), exp.peakMode ? 1U : 0U,
                              exp.capturedInverted ? 1U : 0U, static_cast<unsigned long>(refGen),
                              static_cast<unsigned long long>(vsB), static_cast<unsigned long long>(t0B),
                              static_cast<unsigned long long>(spB), static_cast<unsigned long>(vdB),
                              static_cast<unsigned long>(sdB));
        CHECK(n > 0);
        static const char kHex[] = "0123456789ABCDEF";
        std::size_t pos = static_cast<std::size_t>(n);
        for(std::size_t i = 0; i < RemoteRefData::kSampleCount; ++i) {
            const std::uint16_t u = static_cast<std::uint16_t>(exp.samples[i]);
            line[pos++] = kHex[(u >> 12) & 0xFU];
            line[pos++] = kHex[(u >> 8) & 0xFU];
            line[pos++] = kHex[(u >> 4) & 0xFU];
            line[pos++] = kHex[u & 0xFU];
        }
        line[pos] = '\0';
        RemoteRefData parsed{};
        CHECK(parseRefLine(line, parsed));
        CHECK(parsed.valid && parsed.channel == kChannelCount && parsed.refGeneration == refGen);
        ScopeModel dstModel; /* Math is OFF on dstModel! */
        CHECK(!dstModel.mathEnabled());
        ScopeModel::RefWaveformExport imp{};
        imp.valid = parsed.valid;
        imp.channel = parsed.channel;
        imp.peakMode = parsed.peakMode;
        imp.capturedInverted = parsed.inverted;
        imp.voltageScale = parsed.voltageScale;
        imp.startTime = parsed.startTime;
        imp.spanSeconds = parsed.spanSeconds;
        imp.voltsPerDiv = parsed.voltsPerDiv;
        imp.secPerDiv = parsed.secPerDiv;
        imp.samples = parsed.samples;
        CHECK(dstModel.importRefWaveform(imp));
        CHECK(dstModel.refValid() && dstModel.refChannel() == kChannelCount);
        /* Verify imported time-domain M1 Ref preserves voltage scaling even when Math is switched to FFT. */
        double loOff = 0.0, hiOff = 0.0;
        CHECK(dstModel.sampleRefScreenRange(0.0, 1.0, loOff, hiOff));
        dstModel.configureMath(true, MathOperation::Fft, 0, 1);
        double loFft = 0.0, hiFft = 0.0;
        CHECK(dstModel.sampleRefScreenRange(0.0, 1.0, loFft, hiFft));
        CHECK(std::abs(loFft - loOff) < 1e-6 && std::abs(hiFft - hiOff) < 1e-6);
    }

    /* 7. STATE? "lbls" parsing (Zynq -> PC reverse label sync). */
    {
        RemoteScopeState lblState{};
        const char* json =
            "{\"tb_ns\":1000,\"rate\":250000000,\"acq\":\"RUN\",\"trig_src\":1,\"trig_edge\":\"RISE\","
            "\"trig_mv\":0,\"ch\":[{\"on\":true,\"mv\":200,\"off\":0,\"c\":0,\"inv\":0,\"p\":1},"
            "{\"on\":true,\"mv\":200,\"off\":0,\"c\":0,\"inv\":0,\"p\":1},"
            "{\"on\":true,\"mv\":200,\"off\":0,\"c\":0,\"inv\":0,\"p\":1},"
            "{\"on\":false,\"mv\":200,\"off\":0,\"c\":0,\"inv\":0,\"p\":1}],"
            "\"lbls\":[[\"VCC_3V3\",210,145],[\"CLK\\\"1M\",180,120],[\"\",180,120],[\"SW_OUT\",750,320]]}";
        CHECK(parseStateJson(json, lblState));
        CHECK(lblState.hasLabels);
        CHECK(lblState.labels[0] == "VCC_3V3" && lblState.labelPosX[0] == 210U && lblState.labelPosY[0] == 145U);
        CHECK(lblState.labels[1] == "CLK\"1M" && lblState.labelPosX[1] == 180U && lblState.labelPosY[1] == 120U);
        CHECK(lblState.labels[2].empty());
        CHECK(lblState.labels[3] == "SW_OUT" && lblState.labelPosX[3] == 750U && lblState.labelPosY[3] == 320U);
    }

    std::puts("pc_host_tests PASSED (all assertions)");
    return 0;
}
