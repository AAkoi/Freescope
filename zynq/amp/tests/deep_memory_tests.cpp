#include "deep_memory.hpp"
#include "scope_model.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if(!(cond)) {                                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            std::exit(1);                                                                   \
        }                                                                                   \
    } while(0)

namespace {

void testPyramidAndShrinking(freescope::c4::DeepMemoryPool& pool)
{
    /* Non-power-of-two odd length spanning all 3 pyramid levels (L1/16, L2/256, L3/4096). */
    constexpr std::size_t kN = 70003u;
    for(std::size_t ch = 0; ch < freescope::c4::kDeepChannels; ++ch) {
        std::int16_t* raw = pool.mutableChannelData(ch);
        CHECK(raw != nullptr);
        for(std::size_t i = 0; i < kN; ++i) {
            const std::int32_t v = static_cast<std::int32_t>(
                ((i * 1103515245u + 12345u + ch * 977u) >> 16) & 0x7FFFu) - 16384;
            raw[i] = static_cast<std::int16_t>(v);
        }
        raw[0] = -31000;
        raw[15] = 30500;
        raw[16] = -30400;
        raw[255] = 31100;
        raw[4095] = -31200;
        raw[4096] = 31300;
        raw[37123] = 32700;
        raw[kN - 1u] = -32700;
    }
    const bool loaded1 = pool.loadRawAndBuild(kN, 250.0e6, 2.0 / 256.0, 1u);
    CHECK(loaded1);

    auto brute = [&](std::size_t ch, std::size_t a, std::size_t b) -> freescope::c4::DeepMinMax {
        const std::int16_t* raw = pool.channelData(ch);
        std::int16_t lo = raw[a];
        std::int16_t hi = lo;
        for(std::size_t i = a + 1u; i <= b; ++i) {
            if(raw[i] < lo) lo = raw[i];
            if(raw[i] > hi) hi = raw[i];
        }
        return {lo, hi};
    };

    const std::pair<std::size_t, std::size_t> cases[] = {
        {0u, 0u}, {0u, 15u}, {0u, 16u}, {1u, 255u}, {15u, 4096u},
        {0u, 4095u}, {0u, 4096u}, {4096u, 8191u}, {17u, 12345u},
        {30000u, 40000u}, {37120u, 37130u}, {65536u, kN - 1u},
        {0u, kN - 1u}, {kN - 1u, kN - 1u}, {123u, 69999u},
    };
    for(std::size_t ch = 0; ch < freescope::c4::kDeepChannels; ++ch) {
        for(const auto& c : cases) {
            const auto got = pool.queryMinMax(ch, c.first, c.second);
            const auto exp = brute(ch, c.first, c.second);
            CHECK(got.lo == exp.lo && got.hi == exp.hi);
        }
    }
    const auto swapped = pool.queryMinMax(0u, 5000u, 100u);
    const auto normal = pool.queryMinMax(0u, 100u, 5000u);
    CHECK(swapped.lo == normal.lo && swapped.hi == normal.hi);
    const auto oob = pool.queryMinMax(0u, kN + 500u, kN + 1000u);
    CHECK(oob.lo == -32700 && oob.hi == -32700);

    /* Shrink capture from 70,003 down to 1,000 samples — verify ZERO stale extremes leak! */
    for(std::size_t ch = 0; ch < freescope::c4::kDeepChannels; ++ch) {
        std::int16_t* raw = pool.mutableChannelData(ch);
        for(std::size_t i = 0; i < 1000u; ++i) {
            raw[i] = static_cast<std::int16_t>(100 + static_cast<int>(i % 50u));
        }
    }
    const bool loaded2 = pool.loadRawAndBuild(1000u, 10.0e6, 2.0 / 256.0, 2u);
    CHECK(loaded2);
    const auto shrunk = pool.queryMinMax(0u, 0u, 999u);
    CHECK(shrunk.lo == 100 && shrunk.hi == 149);
}

void testDoubleBufferedChunked10Mpts(freescope::c4::DeepMemoryPool& pool)
{
    /* Seed Bank A with a 4 kpts record first, then stage a 10 Mpts capture into Bank B in chunks.
       While staging is in progress, the active view MUST remain untouched (4096 pts, rev 10)! */
    const bool seedOk = pool.captureSimulated(4096u, 1.0e-6, 10u, 0.0);
    CHECK(seedOk);
    CHECK(pool.activeSampleCount() == 4096u);
    const std::int16_t* ptrBefore = pool.channelData(0u);

    const auto t0 = std::chrono::steady_clock::now();
    const bool started = pool.beginChunkedCapture(10000000u, 0.5, 42u, 0.0, true, 0u, 0.0);
    CHECK(started);
    CHECK(pool.captureInProgress());
    int chunks = 0;
    bool committed = false;
    while(!committed) {
        /* Before final chunk commits, active bank stays completely coherent on the previous record! */
        CHECK(pool.activeSampleCount() == 4096u);
        CHECK(pool.channelData(0u) == ptrBefore);
        committed = pool.stepChunkedCapture(1048576u);
        ++chunks;
        CHECK(chunks <= 16);
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double genMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

    CHECK(!pool.captureInProgress());
    CHECK(pool.activeSampleCount() == 10000000u);
    CHECK(pool.revision() == 42u);
    if(pool.doubleBuffered()) {
        CHECK(pool.channelData(0u) != ptrBefore);
    }
    CHECK(std::abs(pool.sampleRateHz() - 2.0e6) < 1.0);
    const double coveredSeconds = static_cast<double>(pool.activeSampleCount()) / pool.sampleRateHz();
    CHECK(coveredSeconds >= 5.0 - 1e-9);

    /* Exact full-rate aggregates MUST preserve physical 500 kHz input frequency AND C3's +0.70V glitch (1.10 Vpp)! */
    const auto& cv0 = pool.captureView().channels[0];
    const auto& cv2 = pool.captureView().channels[2];
    CHECK(std::abs(cv0.measurements.frequencyHz - 500000.0) < 10.0);
    CHECK(std::abs(cv0.measurements.peakToPeakVolts - 0.80) < 0.01);
    CHECK(std::abs(cv0.measurements.rmsVolts - 0.2828) < 0.01);
    CHECK(std::abs(cv2.measurements.peakToPeakVolts - 1.10) < 0.01);

    /* Query 512 paired display bins across 10 Mpts and verify glitch detection + speed. */
    const auto q0 = std::chrono::steady_clock::now();
    std::int16_t maxSeenC3 = -32768;
    for(std::size_t bin = 0; bin < 512u; ++bin) {
        const std::size_t a = (bin * 10000000u) / 512u;
        const std::size_t b = std::min<std::size_t>(9999999u, ((bin + 1u) * 10000000u) / 512u);
        const auto mm = pool.queryMinMax(2u, a, b);
        if(mm.hi > maxSeenC3) maxSeenC3 = mm.hi;
    }
    const auto q1 = std::chrono::steady_clock::now();
    const double queryUs = std::chrono::duration<double, std::micro>(q1 - q0).count();
    CHECK(maxSeenC3 == 22938);

    /* Verify ScopeModel ingestion, unaliased full-rate Vpp, header refresh, and v2 settings round-trip! */
    freescope::ScopeModel model;
    model.setMemoryDepth(freescope::MemoryDepth::Pts10M);
    CHECK(model.targetRecordLength() == 10000000u);
    CHECK(model.setTimebaseSecondsPerDivision(0.5));
    const auto i0 = std::chrono::steady_clock::now();
    const bool ingested = model.ingestExternalCapture(pool.captureView());
    const auto i1 = std::chrono::steady_clock::now();
    CHECK(ingested);
    const double ingestUs = std::chrono::duration<double, std::micro>(i1 - i0).count();

    const auto& hdr = model.statusHeader();
    CHECK(hdr.recordLength == "10 Mpts");
    CHECK(hdr.sampleRate == "2 MSa/s");
    CHECK(hdr.timePerDiv == "500 ms/");

    const auto mC1 = model.rawMeasurements(0u);
    CHECK(std::abs(mC1.frequencyHz - 500000.0) < 100.0);
    const auto mC3 = model.rawMeasurements(2u);
    CHECK(std::abs(mC3.peakToPeakVolts - 1.10) < 0.02);

    std::uint8_t buf[freescope::kSettingsBufferCapacity]{};
    const std::size_t savedBytes = model.saveSettings(buf, sizeof(buf));
    CHECK(savedBytes > 0u);
    freescope::ScopeModel restored;
    CHECK(restored.loadSettings(buf, savedBytes));
    CHECK(restored.memoryDepth() == freescope::MemoryDepth::Pts10M);

    /* Verify Normal/Single trigger gating against exact quantized swing (13106 Q8 = 399.963 mV)! */
    const bool normExactEdgeReject = pool.beginChunkedCapture(
        65536u, 1.0e-3, 99u, 0.400, true, 0u, 0.0, freescope::CaptureMode::Normal);
    CHECK(!normExactEdgeReject);
    const bool singleRejected = pool.beginChunkedCapture(
        65536u, 1.0e-3, 99u, -0.9, true, 0u, 0.0, freescope::CaptureMode::Single);
    CHECK(!singleRejected);
    /* In-range Normal & Single commits + C3 glitch trigger alignment at midpoint! */
    const bool normAccepted = pool.captureSimulated(
        65536u, 1.0e-3, 100u, 0.0, 0.15, true, 0u, freescope::CaptureMode::Normal);
    CHECK(normAccepted);
    CHECK(pool.revision() == 100u);
    const bool singleGlitchCommit = pool.captureSimulated(
        65536u, 1.0e-3, 101u, 0.0, 0.50, true, 2u, freescope::CaptureMode::Single);
    CHECK(singleGlitchCommit);
    CHECK(pool.revision() == 101u);
    CHECK(pool.channelData(2u)[65536u / 2u] == 22938); /* Glitch placed right at trigger midpoint! */
    const auto fullMm = pool.queryMinMax(2u, 0u, 65535u);
    CHECK(fullMm.hi == 22938);

    /* Verify Sprint 3.2 real trigger qualification for Runt / Window / SlewRate / PulseWidth! */
    freescope::c4::DeepTriggerConfig cfg{};
    cfg.source = 0u;
    cfg.captureMode = freescope::CaptureMode::Normal;
    /* Runt: C1 sine peaks at ~0.40 V -> [0.10 V, 0.60 V] qualifies as positive runt; [0.10 V, 0.30 V] does NOT! */
    cfg.type = freescope::TriggerType::Runt;
    cfg.slope = freescope::TriggerSlope::Rising;
    cfg.lowerVolts = 0.10;
    cfg.upperVolts = 0.30;
    CHECK(!pool.beginChunkedCapture(4096u, 1.0e-6, 102u, cfg, 0.0));
    cfg.upperVolts = 0.60;
    CHECK(pool.captureSimulated(4096u, 1.0e-6, 103u, cfg, 0.0));
    CHECK(pool.revision() == 103u);

    /* Window: C1 sine [-0.40, +0.40] enters [0.10, 0.30]; never enters [0.50, 0.70]! */
    cfg.type = freescope::TriggerType::Window;
    cfg.lowerVolts = 0.50;
    cfg.upperVolts = 0.70;
    CHECK(!pool.beginChunkedCapture(4096u, 1.0e-6, 104u, cfg, 0.0));
    cfg.lowerVolts = 0.10;
    cfg.upperVolts = 0.30;
    CHECK(pool.captureSimulated(4096u, 1.0e-6, 105u, cfg, 0.0));
    CHECK(pool.revision() == 105u);

    /* SlewRate: C1 is 500 kHz, 0.40 V peak -> -0.25 V to +0.25 V takes ~429.8 ns;
       Less 410 ns MUST reject, Less 450 ns MUST accept! */
    cfg.type = freescope::TriggerType::SlewRate;
    cfg.slope = freescope::TriggerSlope::Rising;
    cfg.pulseCondition = freescope::PulseCondition::Less;
    cfg.lowerVolts = -0.25;
    cfg.upperVolts = 0.25;
    cfg.pulseWidthSeconds = 410.0e-9;
    CHECK(!pool.beginChunkedCapture(4096u, 1.0e-6, 106u, cfg, 0.0));
    cfg.pulseWidthSeconds = 450.0e-9;
    CHECK(pool.captureSimulated(4096u, 1.0e-6, 107u, cfg, 0.0));
    CHECK(pool.revision() == 107u);

    /* Codex R2 regressions: C3 glitch Window Enter, Falling Edge trailing edge, PulseWidth trailing edge! */
    freescope::c4::DeepTriggerConfig gcfg{};
    gcfg.source = 2u;
    gcfg.captureMode = freescope::CaptureMode::Normal;
    gcfg.type = freescope::TriggerType::Window;
    gcfg.slope = freescope::TriggerSlope::Rising;
    gcfg.lowerVolts = 0.50;
    gcfg.upperVolts = 0.80;
    CHECK(pool.captureSimulated(65536u, 1.0e-3, 108u, gcfg, 0.0));
    CHECK(pool.channelData(2u)[65536u / 2u] == 22938);

    gcfg.type = freescope::TriggerType::Edge;
    gcfg.slope = freescope::TriggerSlope::Falling;
    gcfg.levelVolts = 0.50;
    CHECK(pool.captureSimulated(65536u, 1.0e-3, 109u, gcfg, 0.0));
    CHECK(pool.channelData(2u)[65536u / 2u - 1u] == 22938);
    CHECK(pool.channelData(2u)[65536u / 2u] != 22938);

    gcfg.type = freescope::TriggerType::PulseWidth;
    gcfg.slope = freescope::TriggerSlope::Rising;
    gcfg.pulseCondition = freescope::PulseCondition::Less;
    gcfg.levelVolts = 0.50;
    gcfg.pulseWidthSeconds = 1.0e-3;
    CHECK(pool.captureSimulated(65536u, 1.0e-3, 110u, gcfg, 0.0));
    CHECK(pool.channelData(2u)[65536u / 2u - 1u] == 22938);
    CHECK(pool.channelData(2u)[65536u / 2u] != 22938);

    std::cout << "deep_memory_tests: chunked 10Mpts (" << chunks << " chunks) gen=" << genMs
              << " ms, 512-pair query=" << queryUs << " us, ScopeModel ingest=" << ingestUs << " us\n";

    /* Verify measurement timebase-invariance across 1 us/div .. 10 ms/div with Auto memory depth! */
    const double sweepTb[] = {1.0e-6, 10.0e-6, 100.0e-6, 1.0e-3, 10.0e-3};
    freescope::ScopeModel invModel;
    invModel.setMemoryDepth(freescope::MemoryDepth::Auto);
    CHECK(invModel.addMeasurementItem(0u, freescope::MeasurementType::RiseTime));
    freescope::c4::DeepTriggerConfig invCfg{};
    invCfg.source = 0u;
    invCfg.injectDemoGlitch = false;
    for(std::size_t k = 0; k < 5u; ++k) {
        CHECK(invModel.setTimebaseSecondsPerDivision(sweepTb[k]));
        const std::size_t depth = invModel.targetRecordLength();
        CHECK(pool.captureSimulated(depth, sweepTb[k], 200u + k, invCfg, 0.0));
        CHECK(invModel.ingestExternalCapture(pool.captureView()));
        const auto m = invModel.rawMeasurements(0u);
        const double tr = invModel.measurementResults()[0].current;
        CHECK(std::abs(m.frequencyHz - 500000.0) < 500.0);
        CHECK(std::abs(m.peakToPeakVolts - 0.80) < 0.01);
        CHECK(std::abs(m.rmsVolts - 0.2828) < 0.005);
        CHECK(tr > 520.0e-9 && tr < 660.0e-9);
    }

    /* C4 (250 kHz, 22% duty -> 880 ns positive pulse, 12 ns edge) PulseWidth & SlewRate triggers! */
    freescope::c4::DeepTriggerConfig pcfg{};
    pcfg.source = 3u;
    pcfg.captureMode = freescope::CaptureMode::Normal;
    pcfg.type = freescope::TriggerType::PulseWidth;
    pcfg.slope = freescope::TriggerSlope::Rising;
    pcfg.pulseCondition = freescope::PulseCondition::Less;
    pcfg.levelVolts = 0.0;
    pcfg.pulseWidthSeconds = 950.0e-9; /* 880 ns < 950 ns -> MUST qualify */
    pcfg.injectDemoGlitch = false;
    CHECK(pool.captureSimulated(4096u, 1.0e-6, 301u, pcfg, 0.0));
    pcfg.pulseWidthSeconds = 700.0e-9; /* 880 ns < 700 ns -> MUST reject */
    CHECK(!pool.captureSimulated(4096u, 1.0e-6, 302u, pcfg, 0.0));

    /* C3 (500 kHz, 12 ns raised-cosine edge) SlewRate between -0.32 V and +0.32 V (~7.08 ns). */
    freescope::c4::DeepTriggerConfig scfg{};
    scfg.source = 2u;
    scfg.captureMode = freescope::CaptureMode::Normal;
    scfg.type = freescope::TriggerType::SlewRate;
    scfg.slope = freescope::TriggerSlope::Rising;
    scfg.pulseCondition = freescope::PulseCondition::Less;
    scfg.lowerVolts = -0.32;
    scfg.upperVolts = 0.32;
    scfg.pulseWidthSeconds = 15.0e-9; /* ~7.08 ns < 15 ns -> MUST qualify */
    scfg.injectDemoGlitch = false;
    CHECK(pool.captureSimulated(4096u, 1.0e-6, 303u, scfg, 0.0));
    scfg.pulseCondition = freescope::PulseCondition::Greater;
    scfg.pulseWidthSeconds = 20.0e-9; /* ~7.08 ns > 20 ns -> MUST reject */
    CHECK(!pool.captureSimulated(4096u, 1.0e-6, 304u, scfg, 0.0));
}

} // namespace

int main()
{
    auto bankA = std::make_unique<freescope::c4::DeepMemoryStorage>();
    auto bankB = std::make_unique<freescope::c4::DeepMemoryStorage>();
    freescope::c4::DeepMemoryPool pool;
    CHECK(pool.attach(bankA.get(), bankB.get()));
    CHECK(pool.doubleBuffered());
    testPyramidAndShrinking(pool);
    testDoubleBufferedChunked10Mpts(pool);
    std::cout << "All deep_memory_tests PASSED (storage="
              << sizeof(freescope::c4::DeepMemoryStorage) << " bytes/bank <= "
              << freescope::c4::kDeepMemoryRegionBytes << " bytes).\n";
    return 0;
}
