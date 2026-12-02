#include "dsp_bridge.hpp"
#include "display_dsp.hpp"
#include "system_budget.hpp"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#ifdef _WIN32
#include <malloc.h>
#endif

namespace {
std::size_t allocations = 0;

void* allocate(std::size_t size)
{
    ++allocations;
    if(void* result = std::malloc(size == 0 ? 1 : size)) return result;
    std::abort();
}

void* allocateAligned(std::size_t size, std::align_val_t alignment)
{
    ++allocations;
    const std::size_t bytes = size == 0 ? 1 : size;
    const std::size_t boundary = static_cast<std::size_t>(alignment);
#ifdef _WIN32
    if(void* result = _aligned_malloc(bytes, boundary)) return result;
#else
    void* result = nullptr;
    if(::posix_memalign(&result, boundary, bytes) == 0) return result;
#endif
    std::abort();
}

void freeAligned(void* memory) noexcept
{
#ifdef _WIN32
    _aligned_free(memory);
#else
    std::free(memory);
#endif
}
}

void* operator new(std::size_t size) { return allocate(size); }
void* operator new[](std::size_t size) { return allocate(size); }
void* operator new(std::size_t size, std::align_val_t alignment) { return allocateAligned(size, alignment); }
void* operator new[](std::size_t size, std::align_val_t alignment) { return allocateAligned(size, alignment); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept { return allocate(size); }
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept { return allocate(size); }
void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept { return allocateAligned(size, alignment); }
void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept { return allocateAligned(size, alignment); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { freeAligned(p); }
void operator delete[](void* p, std::align_val_t) noexcept { freeAligned(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { freeAligned(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { freeAligned(p); }

namespace {
using namespace freescope::dsp;
constexpr std::size_t kN = 8192;
double analog[4 * kN + 2];
double values[kN];
double corrected[kN];
std::uint8_t raw[kN];
std::int8_t codes[kN];
std::int16_t wave[kN], waveB[kN];
float re[kN], im[kN], bins[kN / 2 + 1];
double reDouble[kN], imDouble[kN];
double metrics[20]{};

void near(double a, double b, double tolerance)
{
    if(std::fabs(a - b) > tolerance || !std::isfinite(a)) {
        std::fprintf(stderr, "actual %.12g expected %.12g tolerance %.12g\n", a, b, tolerance);
        assert(false);
    }
}

std::int16_t q88(double code)
{
    return saturateInt16(std::lround(code * 256.0));
}

void testAnalog()
{
    SourceConfig sc;
    sc.shape = Shape::Dc;
    sc.events[0] = {1e-6, 10e-6, 0.5, 0.0, 0.0};
    sc.eventCount = 1;
    AnalogSource source(sc);
    FrontEndConfig fc;
    fc.voltsPerDivision = 0.2;
    fc.bandwidthHz = 20e6;
    FrontEnd front;
    constexpr double rate = 1e9;
    front.configure(fc, rate);
    front.process(source, 0, kN, values);
    double max = 0.0;
    for(double v : values) if(v > max) max = v;
    metrics[0] = 100.0 * (max / 0.5 - 1.0);
    assert(metrics[0] >= 0.0 && metrics[0] < 2.0);
    near(values[kN - 1], 0.5, 1e-7);

    sc = {};
    sc.amplitudeVpp = 1.0;
    sc.frequencyHz = fc.bandwidthHz;
    source.configure(sc);
    fc.filter = FilterType::Butterworth4;
    front.configure(fc, rate);
    front.process(source, 0, kN, values);
    const auto fit = fitSine3(values, kN, 1024, 1, sc.frequencyHz / rate);
    assert(fit.ok);
    metrics[1] = 20.0 * std::log10(fit.amplitude / 0.5);
    near(metrics[1], -3.0103, 0.002);

    sc.shape = Shape::Dc;
    sc.offsetVolts = 0.4;
    source.configure(sc);
    fc.acCoupled = true;
    fc.acCornerHz = 1e5;
    front.configure(fc, rate);
    front.process(source, 0, kN, values);
    for(double v : values) near(v, 0.0, 1e-12);
    fc.acCoupled = false;
    fc.inputNoiseRmsVolts = 0.02;
    front.configure(fc, rate);
    StatsAccumulator noise;
    for(int block = 0; block < 32; ++block) {
        front.process(source, static_cast<SampleIndex>(block) * static_cast<SampleIndex>(kN), kN, values);
        if(block > 0) for(double v : values) noise.add(v);
    }
    metrics[2] = noise.stddev();
    near(metrics[2], fc.inputNoiseRmsVolts, 0.001);
    fc.bandwidthHz = 0.36 * rate;
    fc.filter = FilterType::Bessel4;
    front.configure(fc, rate);
    noise.reset();
    for(int block = 0; block < 12; ++block) {
        front.process(source, static_cast<SampleIndex>(block) * static_cast<SampleIndex>(kN), kN, values);
        if(block > 0) for(double v : values) noise.add(v);
    }
    near(noise.stddev(), fc.inputNoiseRmsVolts, 0.0005);
    const auto eps = std::numeric_limits<std::uint64_t>::max();
    assert(unitFromBits(0) > 0.0 && unitFromBits(eps) < 1.0);
}

void testLvds()
{
    Rng rng(31);
    for(const auto mode : {AdcMode::Single, AdcMode::Dual, AdcMode::Quad}) {
        AdcConfig adcConfig;
        adcConfig.mode = mode;
        Hmcad1511Model adc;
        assert(adc.sampleRate() == 1e9);
        const auto channels = channelCount(mode);
        const auto step = samplesPerFrame(mode);
        constexpr std::size_t frames = 96;
        std::uint8_t tx[kMaxChannels][frames * kLvdsLanes]{};
        std::uint8_t rx[kMaxChannels][frames * kLvdsLanes]{};
        const std::uint8_t* inputs[]{tx[0], tx[1], tx[2], tx[3]};
        std::uint8_t* outputs[]{rx[0], rx[1], rx[2], rx[3]};
        LvdsFrame sync[frames], ramp[frames], wireSync[frames], wireRamp[frames], reconstructed[frames];
        adcConfig.pattern = AdcTestPattern::Sync;
        adc.configure(adcConfig);
        near(adc.sampleRate(), 1e9 / static_cast<double>(channels), 0.0);
        for(std::size_t ch = 0; ch < channels; ++ch) adc.convert(ch, 0, nullptr, 1, 0.0, frames * step, tx[ch]);
        packFrames(mode, inputs, frames, sync);
        adcConfig.pattern = AdcTestPattern::Ramp;
        adc.configure(adcConfig);
        for(std::size_t ch = 0; ch < channels; ++ch) adc.convert(ch, 13, nullptr, 1, 0.0, frames * step, tx[ch]);
        packFrames(mode, inputs, frames, ramp);
        std::array<LvdsLaneSkew, kLvdsLanes> skew{};
        for(auto& lane : skew) {
            const auto test = rng.next();
            lane = {static_cast<std::uint8_t>(test & 7u), (test & 8u) != 0};
        }
        LvdsLink link;
        link.configure(skew);
        link.transmit(sync, frames, wireSync);
        link.reset();
        link.transmit(ramp, 9, wireRamp);
        link.transmit(ramp + 9, frames - 9, wireRamp + 9);
        const auto training = trainLvds(mode, wireSync, frames, wireRamp, frames);
        assert(training.ok && training.laneOrderOk && training.laneFailMask == 0);
        LvdsReceiver receiver;
        receiver.configure(training.align);
        receiver.receive(wireRamp, frames, reconstructed);
        unpackFrames(mode, reconstructed, frames, outputs);
        for(std::size_t ch = 0; ch < channels; ++ch)
            for(std::size_t k = 0; k < (frames - 1) * step; ++k) assert(tx[ch][k] == rx[ch][k + step]);
    }
}

void testCalibration()
{
    constexpr double tone = 513.0 / static_cast<double>(kN);
    for(std::size_t i = 0; i < 4 * kN + 2; ++i)
        analog[i] = 0.65 * std::cos(kTwoPi * tone * (static_cast<double>(i) - 1.0) / 4.0 + 0.21);
    Hmcad1511Model adc;
    AdcConfig config;
    config.noiseRmsLsb = 0.0;
    adc.configure(config);
    adc.convert(0, 0, analog + 1, 4, 0.25e-9, kN, raw);
    for(std::size_t i = 0; i < kN; ++i) values[i] = Hmcad1511Model::decode(raw[i], false);
    const auto ideal = fitSine3(values, kN, 0, 1, tone);
    assert(ideal.ok);
    metrics[3] = effectiveBits(ideal, 256.0);
    assert(metrics[3] > 7.8 && metrics[3] < 8.2);

    config.noiseRmsLsb = 1.8;
    config.apertureJitterRmsSeconds = 30e-12;
    adc.configure(config);
    adc.convert(0, 0, analog + 1, 4, 0.25e-9, kN, raw);
    for(std::size_t i = 0; i < kN; ++i) values[i] = Hmcad1511Model::decode(raw[i], false);
    metrics[4] = effectiveBits(fitSine3(values, kN, 0, 1, tone), 256.0);
    assert(metrics[4] < 5.6 && metrics[4] > 4.8);

    config.noiseRmsLsb = 0.0;
    config.apertureJitterRmsSeconds = 0.0;
    config.twosComplement = true;
    config.cores = {{{8.0, 0.08, 0.0}, {-8.0, -0.08, 0.0}, {8.0, 0.08, 0.0}, {-8.0, -0.08, 0.0}}};
    adc.configure(config);
    adc.convert(0, 0, analog + 1, 4, 0.25e-9, kN, raw);
    const auto table = estimateOffsetGain(AdcMode::Single, 0, raw, kN, true, true);
    PlCalibration calibration;
    calibration.configure(AdcMode::Single, true, table);
    calibration.process(0, 0, raw, 141, codes);
    calibration.process(0, 141, raw + 141, kN - 141, codes + 141);
    for(std::size_t i = 0; i < kN; ++i) {
        values[i] = Hmcad1511Model::decode(raw[i], true);
        const auto c = table.core[i % 4];
        const double ref = std::floor((values[i] * 16.0 - c.offsetQ4) * c.gainQ14 / 262144.0 + 0.5);
        near(codes[i], clampValue(ref, -128.0, 127.0), 0.0);
        corrected[i] = codes[i];
    }
    const double spur = 0.5 - tone;
    metrics[5] = 20.0 * std::log10(toneAmplitude(values, kN, spur) / toneAmplitude(corrected, kN, spur));
    assert(metrics[5] > 25.0);
    assert(PlCalibration::correct(127, {-32768, 65535}) == 127);
    assert(PlCalibration::correct(-128, {32767, 65535}) == -128);

    constexpr double skews[]{-0.08, 0.04, 0.08, -0.04};
    for(std::size_t i = 0; i < kN; ++i)
        values[i] = 30.0 * std::cos(kTwoPi * tone * (static_cast<double>(i) + skews[i % 4]) + 0.41) + 2.0;
    const auto skew = estimateCoreSkew(values, kN, tone);
    for(std::size_t i = 0; i < skew.size(); ++i) near(skew[i], skews[i], 1e-10);
    const auto fit = fitSine4(values, kN, tone + 0.15 / static_cast<double>(kN));
    assert(fit.ok);
    near(fit.cyclesPerSample, tone, 1e-8);
    near(fit.amplitude, 30.0, 0.02);
}

void triggerCase(TriggerConfig config, Span<const std::int8_t> input, SampleIndex index, bool rising)
{
    TriggerEngine trigger;
    trigger.configure(config, 4, 3);
    trigger.process(0, input.data, 3);
    trigger.process(3, input.data + 3, input.size - 3);
    TriggerEvent event;
    assert(trigger.pop(event));
    assert(event.index == index && event.rising == rising);
    const auto coupling = config.coupling == TriggerCoupling::HfReject ? 3 : 0;
    assert(event.visibleAt == ((index + coupling) / 4 + trigger.latencyBeats() + 1) * 4);
    assert(!trigger.pop(event));
}

void testTrigger()
{
    TriggerConfig cfg;
    const std::int8_t edge[]{-60, -1, 1, -1, -2, 0, 2, 6};
    triggerCase(cfg, {edge, 8}, 2, true);
    const std::int8_t pulse[]{-64, -64, 64, 64, -64, -64, 64, 64};
    cfg.kind = TriggerKind::Width;
    cfg.timeA = 3;
    triggerCase(cfg, {pulse, 8}, 4, false);
    cfg.kind = TriggerKind::Interval;
    cfg.condition = TimeCondition::Within;
    cfg.timeA = cfg.timeB = 4;
    triggerCase(cfg, {pulse, 8}, 6, true);
    const std::int8_t runt[]{-64, -64, 0, 0, -64, -64};
    cfg.kind = TriggerKind::Runt;
    cfg.runtWidthQualify = true;
    cfg.timeA = cfg.timeB = 2;
    triggerCase(cfg, {runt, 6}, 4, false);
    cfg.kind = TriggerKind::Window;
    triggerCase(cfg, {runt, 6}, 2, true);
    cfg.window = WindowCondition::StayInside;
    cfg.timeA = 1;
    triggerCase(cfg, {runt, 6}, 3, true);
    cfg.kind = TriggerKind::SlewRate;
    cfg.timeA = cfg.timeB = 0;
    triggerCase(cfg, {pulse, 6}, 2, true);
    cfg = {};
    cfg.kind = TriggerKind::Timeout;
    cfg.timeA = 2;
    const std::int8_t high[]{-64, -64, 64, 64, 64, 64};
    triggerCase(cfg, {high, 6}, 4, true);

    std::int8_t filtered[24];
    for(std::size_t i = 0; i < 24; ++i) filtered[i] = i < 8 ? -64 : 64;
    cfg = {};
    cfg.coupling = TriggerCoupling::HfReject;
    triggerCase(cfg, {filtered, 24}, 8, true);
    cfg.coupling = TriggerCoupling::LfReject;
    for(std::size_t i = 0; i < 24; ++i) filtered[i] = i < 12 ? 70 : 115;
    // A negative excursion arms the rising detector after DC priming.
    filtered[9] = 30;
    cfg.hysteresisCodes = 8;
    triggerCase(cfg, {filtered, 24}, 10, true);

    double integerError = 0.0, linearError = 0.0, cubicError = 0.0;
    constexpr SampleIndex coarse = 8;
    for(int i = 1; i <= 100; ++i) {
        const double crossingAt = coarse - static_cast<double>(i) / 101.0;
        std::int8_t data[18];
        for(int j = 0; j < 18; ++j)
            data[j] = static_cast<std::int8_t>(std::lround(100.0 * std::sin(0.45 * (j - crossingAt))));
        // Ignore the phases that quantize the previous sample directly to zero.
        const auto actual = data[coarse - 1] == 0 ? coarse - 1 : coarse;
        const auto linear = refineTrigger({data, 18}, 0, actual, 0.0, true, TriggerCoupling::Dc, CrossingInterpolation::Linear);
        const auto cubic = refineTrigger({data, 18}, 0, actual, 0.0, true, TriggerCoupling::Dc, CrossingInterpolation::Cubic);
        const auto sinc = refineTrigger({data, 18}, 0, actual, 0.0, true, TriggerCoupling::Dc, CrossingInterpolation::Sinc);
        assert(linear.refined && cubic.refined && sinc.refined);
        const double coarseError = static_cast<double>(actual) - crossingAt;
        integerError += coarseError * coarseError;
        linearError += std::pow(coarseError + linear.subSampleOffset, 2);
        cubicError += std::pow(coarseError + cubic.subSampleOffset, 2);
    }
    metrics[6] = std::sqrt(integerError / 100.0);
    metrics[7] = std::sqrt(linearError / 100.0);
    metrics[8] = std::sqrt(cubicError / 100.0);
    assert(metrics[7] < metrics[6] / 20.0);
    assert(metrics[8] < metrics[6] / 20.0);
}

struct Storage {
    std::int8_t ring[kMaxChannels][4096]{};
    std::int16_t primary[kMaxChannels][128]{}, maximum[kMaxChannels][128]{};
    std::int32_t sums[kMaxChannels][128]{};
    AcquisitionBuffers buffers() {
        AcquisitionBuffers b;
        for(std::size_t ch = 0; ch < kMaxChannels; ++ch) {
            b.ring[ch] = {ring[ch], 4096};
            b.primary[ch] = {primary[ch], 128};
            b.maximum[ch] = {maximum[ch], 128};
            b.sum[ch] = {sums[ch], 128};
        }
        return b;
    }
};

std::size_t feed(AcquisitionEngine& engine, const std::int8_t* p, std::size_t n)
{
    return engine.process({{{p, n}, {}, {}, {}}});
}

void testAcquisition()
{
    Storage storage;
    AcquisitionEngine engine;
    AcquisitionConfig c;
    c.points = 20;
    c.preTriggerSamples = 0;
    c.decimation = 100;
    c.capture = CaptureMode::Force;
    for(std::size_t i = 0; i < 2000; ++i) codes[i] = i == 305 || i == 306 ? 100 : 0;
    assert(engine.configure(c, storage.buffers(), {}, 0, 1, 8, 1e9));
    assert(feed(engine, codes, 2000) == 1);
    assert(storage.primary[0][3] == 0);
    c.acquisition = AcquisitionMode::PeakDetect;
    assert(engine.configure(c, storage.buffers(), {}, 0, 1, 8, 1e9));
    assert(feed(engine, codes, 399) == 0);
    assert(feed(engine, codes + 399, 1601) == 1);
    assert(engine.record().maximum[0][3] == 25600 && engine.record().primary[0][3] == 0);
    assert(engine.mode() == CaptureMode::Stop && engine.record().origin == TriggerOrigin::Forced);
    assert(feed(engine, codes, 2000) == 0);
    engine.force();
    assert(feed(engine, codes, 2000) == 1);

    c = {};
    c.points = 16;
    c.preTriggerSamples = 8;
    c.horizontalOffsetSamples = 3;
    c.capture = CaptureMode::Single;
    for(std::size_t i = 0; i < 128; ++i) codes[i] = i < 23 ? -20 : 40;
    assert(engine.configure(c, storage.buffers(), {}, 0, 1, 8, 1e9));
    assert(feed(engine, codes, 47) == 0);
    assert(feed(engine, codes + 47, 1) == 0);
    assert(feed(engine, codes + 48, 1) == 1);
    const auto& record = engine.record();
    assert(record.trigger.index == 23 && record.trigger.visibleAt == 72 && record.firstSample == 18);
    assert(record.primary[0][4] == -20 * 256 && record.primary[0][5] == 40 * 256);
    near(record.alignment.subSampleOffset, -2.0 / 3.0, 1e-12);
    near(captureView(record, 0).triggerPosition(), 4.0 + 1.0 / 3.0, 1e-12);
    near(record.triggerTimeSeconds, (23.0 - 2.0 / 3.0) * 1e-9, 1e-19);
    assert(engine.mode() == CaptureMode::Stop);

    c.capture = CaptureMode::Auto;
    c.autoTimeoutSamples = 52;
    for(auto& v : codes) v = -20;
    assert(engine.configure(c, storage.buffers(), {}, 0, 1, 8, 1e9));
    assert(feed(engine, codes, 95) == 1);
    assert(engine.record().origin == TriggerOrigin::Auto && engine.record().trigger.index == 57);
    for(std::size_t i = 0; i < kN; ++i) codes[i] = i < 57 ? -20 : 20;
    assert(engine.configure(c, storage.buffers(), {}, 0, 1, 8, 1e9));
    assert(feed(engine, codes, 95) == 1);
    assert(engine.record().origin == TriggerOrigin::Digital && engine.record().trigger.index == 57);

    c.capture = CaptureMode::Normal;
    c.holdoffSamples = 65;
    for(std::size_t i = 0; i < kN; ++i) codes[i] = i % 40 < 10 ? -20 : 20;
    assert(engine.configure(c, storage.buffers(), {}, 0, 1, 8, 1e9));
    assert(feed(engine, codes, 171) == 2);
    assert(engine.record().trigger.index == 90);

    Rng rng(119);
    StatsAccumulator rawStats, highResStats, averagedStats;
    c = {};
    c.points = 128;
    c.decimation = 16;
    c.preTriggerSamples = 0;
    c.capture = CaptureMode::Force;
    c.acquisition = AcquisitionMode::HighRes;
    assert(engine.configure(c, storage.buffers(), {}, 0, 1, 8, 1e9));
    for(int frame = 0; frame < 64; ++frame) {
        for(std::size_t i = 0; i < 2048; ++i) {
            codes[i] = static_cast<std::int8_t>(std::lround(12.0 * rng.gaussian()));
            rawStats.add(codes[i]);
        }
        engine.force();
        assert(feed(engine, codes, 2048) == 1);
        for(auto v : engine.record().primary[0]) highResStats.add(v / 256.0);
    }
    metrics[9] = rawStats.stddev() / highResStats.stddev();
    near(metrics[9], 4.0, 0.16);

    c.decimation = 1;
    c.acquisition = AcquisitionMode::Average;
    c.averageFrames = 16;
    assert(engine.configure(c, storage.buffers(), {}, 0, 1, 8, 1e9));
    for(int frame = 0; frame < 512; ++frame) {
        for(std::size_t i = 0; i < 128; ++i) codes[i] = static_cast<std::int8_t>(std::lround(12.0 * rng.gaussian()));
        engine.force();
        assert(feed(engine, codes, 128) == (frame % 16 == 15 ? 1u : 0u));
        if(frame % 16 == 15)
            for(auto v : engine.record().primary[0]) averagedStats.add(v / 256.0);
    }
    assert(engine.record().combinedFrames == 16);
    metrics[10] = rawStats.stddev() / averagedStats.stddev();
    near(metrics[10], 4.0, 0.2);

    c.acquisition = AcquisitionMode::Envelope;
    assert(engine.configure(c, storage.buffers(), {}, 0, 1, 8, 1e9));
    for(std::size_t i = 0; i < 128; ++i) codes[i] = 20;
    assert(feed(engine, codes, 128) == 1);
    for(std::size_t i = 0; i < 128; ++i) codes[i] = -7;
    engine.force();
    assert(feed(engine, codes, 128) == 1);
    assert(engine.record().combinedFrames == 2);
    assert(engine.record().primary[0][0] == -7 * 256 && engine.record().maximum[0][0] == 20 * 256);
}

void testPipeline()
{
    Storage directStorage, lvdsStorage;
    SignalPipeline direct, lvds;
    AcquisitionConfig c;
    c.capture = CaptureMode::Single;
    c.points = 96;
    c.preTriggerSamples = 24;
    for(const auto mode : {AdcMode::Single, AdcMode::Dual, AdcMode::Quad}) {
        SignalPipelineConfig cfg;
        cfg.adc.mode = mode;
        cfg.adc.noiseRmsLsb = 0.2;
        cfg.triggerChannel = channelCount(mode) - 1;
        for(std::size_t ch = 0; ch < channelCount(mode); ++ch) {
            cfg.channels[ch].source.frequencyHz = channelSampleRate(cfg.adc) / 60.0;
            cfg.channels[ch].source.amplitudeVpp = 0.65 - 0.1 * static_cast<double>(ch);
            cfg.channels[ch].source.phaseCycles = static_cast<double>(ch) * 0.1;
            cfg.channels[ch].frontEnd.inputNoiseRmsVolts = 0.001;
        }
        assert(direct.configure(cfg, c, directStorage.buffers()));
        cfg.useLvds = true;
        for(std::size_t i = 0; i < kLvdsLanes; ++i) {
            cfg.skew[i] = {static_cast<std::uint8_t>(i), i % 2 != 0};
            cfg.align[i] = {cfg.skew[i].bitDelay, cfg.skew[i].inverted};
        }
        assert(lvds.configure(cfg, c, lvdsStorage.buffers()));
        assert(direct.processBeats(150) == 1);
        assert(lvds.processBeats(7) == 0);
        assert(lvds.processBeats(144) == 1);
        const auto& a = direct.acquisition().record();
        const auto& b = lvds.acquisition().record();
        assert(a.channels == channelCount(mode) && b.channels == a.channels);
        assert(a.firstSample == b.firstSample && a.trigger.index == b.trigger.index);
        assert(b.trigger.visibleAt - a.trigger.visibleAt == static_cast<SampleIndex>(samplesPerFrame(mode)));
        for(std::size_t ch = 0; ch < a.channels; ++ch)
            for(std::size_t i = 0; i < a.primary[ch].size; ++i) assert(a.primary[ch][i] == b.primary[ch][i]);
    }
}

void testMeasurements()
{
    SourceConfig sc;
    sc.shape = Shape::Pulse;
    sc.frequencyHz = 1000.0;
    sc.amplitudeVpp = 2.0;
    sc.offsetVolts = 0.25;
    sc.dutyCycle = 0.4;
    sc.riseSeconds = 32e-6;
    sc.fallSeconds = 48e-6;
    sc.phaseCycles = -0.1;
    AnalogSource pulse(sc);
    constexpr double dt = 1e-6;
    const VoltScale scale{0.02, 0.0};
    for(std::size_t i = 0; i < kN; ++i) {
        const double t = static_cast<double>(i) * dt;
        const auto phase = i % 1000;
        const double ringing = phase >= 132 && phase < 136 ? 0.72 :
            (phase >= 542 && phase < 547 ? -0.42 : 0.0);
        wave[i] = q88(scale.toCode(pulse.voltage(t) + ringing));
        waveB[i] = q88(scale.toCode(pulse.voltage(t - 125e-6)));
    }
    const WaveformView a{{wave, 8001}, scale, dt, 0.0};
    const WaveformView b{{waveB, 8001}, scale, dt, 0.0};
    const auto m = measure(a);
    assert(m.flags == Diagnostic::Ok && m.levels.bimodal);
    near(m.vmax.value, 1.97, 0.001);
    near(m.vmin.value, -1.17, 0.001);
    near(m.vpp.value, 3.14, 0.001);
    near(m.vtop.value, 1.25, 0.006);
    near(m.vbase.value, -0.75, 0.006);
    near(m.vamp.value, 2.0, 0.012);
    near(m.mean.value, 0.05, 0.006);
    near(m.cycleMean.value, 0.05, 0.006);
    near(m.rms.value, 0.95, 0.04);
    near(m.cycleRms.value, 0.95, 0.04);
    near(m.acRms.value, 0.95, 0.04);
    near(m.area.value, 0.05 * 0.008, 5e-5);
    near(m.cycleArea.value, 0.05 * 0.007, 5e-5);
    near(m.overshootPosPct.value, 36.0, 0.4);
    near(m.overshootNegPct.value, 21.0, 0.4);
    near(m.frequency.value, 1000.0, 0.01);
    near(m.period.value, 1e-3, 1e-9);
    near(m.riseTime.value, 32e-6, 0.3e-6);
    near(m.fallTime.value, 48e-6, 0.3e-6);
    near(m.posWidth.value, 400e-6, 0.3e-6);
    near(m.negWidth.value, 600e-6, 0.3e-6);
    near(m.posDuty.value, 40.0, 0.05);
    near(m.negDuty.value, 60.0, 0.05);
    near(m.edgeCount.value, 16.0, 0.0);
    metrics[11] = m.riseTime.value * 1e6;
    MeasurementConfig custom;
    custom.lowFraction = 0.2;
    custom.highFraction = 0.8;
    near(measure(a, custom).riseTime.value, 24e-6, 0.3e-6);
    const auto timing = measureChannelTiming(a, b);
    assert(timing.delay.valid && timing.phaseDegrees.valid);
    near(timing.delay.value, 125e-6, 0.3e-6);
    near(timing.phaseDegrees.value, -45.0, 0.1);
    const auto setup = estimateAutoSetup(a);
    assert(setup.valid);
    near(setup.voltsPerDivision, 0.5, 1e-12);
    near(setup.offsetVolts, -0.25, 0.01);
    near(setup.secondsPerDivision, 0.0005, 1e-12);
    near(setup.triggerLevelVolts, 0.25, 0.01);

    const std::int16_t clip[]{-32768, 32512, 32512};
    const auto clipping = measure({{clip, 3}, scale, dt});
    assert(hasFlag(clipping.flags, Diagnostic::ClippedLow) && hasFlag(clipping.flags, Diagnostic::ClippedHigh));
    assert(hasFlag(clipping.flags, Diagnostic::InsufficientCycles));
    const std::int16_t dc[]{0, 0};
    assert(hasFlag(measure({{dc, 2}, scale, dt}).flags, Diagnostic::LowAmplitude));
    assert(hasFlag(measure({{clip, 1}, scale, dt}).flags, Diagnostic::InsufficientData));
    const std::int16_t noEdge[]{0, 0, 0, 12000, 12000};
    assert(hasFlag(measure({{noEdge, 5}, scale, dt}).flags, Diagnostic::InsufficientCycles));
    const auto abandonedEdge = measure({{noEdge, 5}, scale, dt}, {0.9, 0.1});
    assert(hasFlag(abandonedEdge.flags, Diagnostic::InsufficientData) && !abandonedEdge.frequency.valid);
    const std::int16_t unqualified[]{2048, 4096};
    const auto noQualifiedEdge = measure({{unqualified, 2}, scale, dt});
    assert(noQualifiedEdge.edgeCount.valid && noQualifiedEdge.edgeCount.value == 1.0);

    StatsAccumulator stats;
    stats.add(1.0); stats.add(2.0); stats.add(3.0);
    assert(stats.count() == 3 && stats.min() == 1.0 && stats.max() == 3.0 && stats.current() == 3.0);
    near(stats.mean(), 2.0, 0.0);
    near(stats.stddev(), std::sqrt(2.0 / 3.0), 1e-15);
    stats.reset();
    assert(stats.count() == 0);

    const double x[]{1, 3, 5, 7};
    const double y[]{4, 3, 2, 1};
    double out[4]{};
    const Span<const double> sx{x, 4}, sy{y, 4};
    const Span<double> dst{out, 4};
    const auto check = [&](MathOperation op, double expected) {
        assert(waveformMath(op, sx, sy, 0.5, dst, 2));
        near(out[3], expected, 1e-12);
    };
    check(MathOperation::Add, 8);
    check(MathOperation::Subtract, 6);
    check(MathOperation::Multiply, 7);
    check(MathOperation::Invert, -7);
    check(MathOperation::Derivative, 4);
    check(MathOperation::Integrate, 6);
    check(MathOperation::MovingAverage, 6);
}

void testSpectrum()
{
    const VoltScale scale{0.01, 0.0};
    constexpr double rate = 819200.0;
    for(const auto window : {SpectrumWindow::Hann, SpectrumWindow::FlatTop}) {
        constexpr double tone = 513.43;
        for(std::size_t i = 0; i < kN; ++i)
            wave[i] = q88(65.0 * std::cos(kTwoPi * tone * static_cast<double>(i) / static_cast<double>(kN)));
        const auto s = computeSpectrum({wave, kN}, scale, rate, window, {re, kN}, {im, kN}, {bins, kN / 2 + 1});
        const auto peak = findSpectrumPeak(s);
        assert(peak.valid);
        const double error = spectrumValue(peak.vrms, SpectrumUnit::Dbv) -
            spectrumValue(0.65 / std::sqrt(2.0), SpectrumUnit::Dbv);
        const auto k = window == SpectrumWindow::Hann ? 12u : 13u;
        metrics[k] = error;
        near(error, 0.0, 0.05);
        near(peak.frequencyHz, tone * 100.0, 1.4);
        const auto high = computeSpectrum({wave, kN}, scale, rate, window,
                                          {reDouble, kN}, {imDouble, kN}, {bins, kN / 2 + 1});
        near(findSpectrumPeak(high).vrms, peak.vrms, 1e-6);
    }
    near(describeWindow(SpectrumWindow::Rectangular, 64).enbwBins, 1.0, 0.0);
    near(describeWindow(SpectrumWindow::Hann, 1024).enbwBins, 1.5, 1e-14);
    near(describeWindow(SpectrumWindow::Hamming, 1024).coherentGain, 0.54, 0.0);
    near(describeWindow(SpectrumWindow::Blackman, 1024).enbwBins, 1.72675737, 1e-8);
    near(describeWindow(SpectrumWindow::BlackmanHarris4, 1024).enbwBins, 2.00435294, 1e-8);
    near(describeWindow(SpectrumWindow::FlatTop, 1024).enbwBins, 3.77024645, 1e-8);
    near(spectrumValue(std::sqrt(0.05), SpectrumUnit::Dbm50), 0.0, 1e-12);
    Rng rng(19);
    for(std::size_t i = 0; i < kN; ++i) {
        const double phase = kTwoPi * 513.0 * static_cast<double>(i) / static_cast<double>(kN);
        wave[i] = q88(55.0 * std::cos(phase) + 0.55 * std::sin(2.0 * phase) + 0.13 * rng.gaussian() + 13.0);
    }
    const auto s = computeSpectrum({wave, kN}, scale, rate, SpectrumWindow::Hann,
                                   {re, kN}, {im, kN}, {bins, kN / 2 + 1});
    const auto q = spectralMetrics(s);
    assert(q.valid && q.fundamental.bin == 513);
    near(q.snrDb, 49.52, 0.4);
    near(q.thdDb, -40.0, 0.15);
    near(q.sfdrDb, 40.0, 0.15);
    near(q.sinadDb, 39.54, 0.15);
    near(q.enob, 6.28, 0.04);
    metrics[14] = q.snrDb; metrics[15] = q.thdDb; metrics[16] = q.sfdrDb; metrics[17] = q.enob;
    assert(!estimateStateLevels({{wave, kN}, scale, 1.0 / rate}).bimodal);
    for(auto& v : wave) v = 1024;
    const auto dc = computeSpectrum({wave, kN}, scale, rate, SpectrumWindow::FlatTop,
                                    {re, kN}, {im, kN}, {bins, kN / 2 + 1});
    near(dc.bins[0], 0.04, 1e-8);
    assert(!findSpectrumPeak(dc).valid && !spectralMetrics(dc).valid);
}

void testDisplayAndBudget()
{
    DisplayColumn columns[90];
    for(std::size_t i = 0; i < kN; ++i) wave[i] = i == 531 ? 30000 : -200;
    assert(decimateMinMax({wave, kN}, {}, {-0.5, static_cast<double>(kN) - 0.5, 0.34}, {columns, 90}));
    assert(columns[5].max == 30000 && columns[5].min == -200);
    for(std::size_t i = 0; i < 128; ++i) wave[i] = q88(75.0 * std::sin(kTwoPi * 0.06 * static_cast<double>(i)));
    float pixels[512];
    constexpr SampleViewport view{10, 110, -0.43};
    for(const auto window : {SincWindow::Lanczos, SincWindow::Blackman}) {
        assert(reconstructSinc({wave, 128}, view, {pixels, 512}, 16, window));
        double square = 0.0;
        for(std::size_t i = 0; i < 512; ++i) {
            const double x = view.left + view.subSampleOffset + (static_cast<double>(i) + 0.5) * 100.0 / 512.0;
            const double error = static_cast<double>(pixels[i]) / 256.0 - 75.0 * std::sin(kTwoPi * 0.06 * x);
            square += error * error;
        }
        metrics[window == SincWindow::Blackman ? 19 : 18] = std::sqrt(square / 512.0);
        assert(square / 512.0 < 0.03);
    }
    std::uint16_t persistence[]{1, 65520, 1024};
    assert(addPersistenceHit({persistence, 3}, 1, 40));
    decayPersistence({persistence, 3}, 32768);
    assert(persistence[0] == 0 && persistence[1] == 32767 && persistence[2] == 512);
    for(const auto mode : {AdcMode::Single, AdcMode::Dual, AdcMode::Quad}) {
        BudgetConfig c;
        c.mode = mode;
        auto b = estimateSystemBudget(c);
        assert(b.valid && b.pipelineBeats == 7 && b.worstCaseRetentionBeats == 8);
        near(b.pipelineNs, 56.0, 0.0);
        near(b.sampleRateHz * static_cast<double>(b.channels), 1e9, 0.0);
        near(b.scanoutBytesPerSecond, 279936000.0, 0.0);
        assert(b.ringBram36 == channelCount(mode) && b.fabric.dsp48 == 8);
        assert(b.ddrOverflow && b.hpBurstOverflow && !b.ramOverflow);
        c.format = FramebufferFormat::Xrgb8888;
        c.dmaDuty = 0.1;
        b = estimateSystemBudget(c);
        near(b.scanoutBytesPerSecond, 559872000.0, 0.0);
        near(b.totalBytesPerSecond, 659872000.0, 0.0);
        assert(!b.ddrOverflow && b.ddrBurstOverflow);
        c.dmaDecimation = 4;
        c.refreshHz = 30.0;
        c.trigger.kind = TriggerKind::Width;
        c.trigger.coupling = TriggerCoupling::HfReject;
        c.preTriggerSlackSamples = 256;
        b = estimateSystemBudget(c);
        assert(b.pipelineBeats == 10 && b.delayBram36 > 0 && !b.ddrBurstOverflow && !b.hpBurstOverflow);
        assert(!b.fabricOverflow && !b.ringSlackOverflow);
        c.ringSamples = 2;
        c.occupied.bram36 = 140;
        c.psCyclesPerFrame = 30e6;
        c.recordSamples = UINT32_MAX;
        b = estimateSystemBudget(c);
        assert(b.fabricOverflow && b.ramOverflow && b.cpuOverflow && b.ringSlackOverflow);
    }
}

} // namespace

int main()
{
    const auto before = allocations;
    testAnalog();
    testLvds();
    testCalibration();
    testTrigger();
    testAcquisition();
    testPipeline();
    testMeasurements();
    testSpectrum();
    testDisplayAndBudget();
    assert(allocations == before);
    std::printf("9 DSP test groups passed, %zu heap allocations\n", allocations - before);
    std::printf("Analog Bessel overshoot %.4f%%, Butterworth cutoff %.4f dB, noise %.6f Vrms\n",
                metrics[0], metrics[1], metrics[2]);
    std::printf("ADC ENOB ideal/noisy %.3f/%.3f bits, calibration spur suppression %.2f dB\n",
                metrics[3], metrics[4], metrics[5]);
    std::printf("Trigger RMS coarse/linear/cubic %.6f/%.6f/%.6f samples\n", metrics[6], metrics[7], metrics[8]);
    std::printf("HighRes/Average noise reduction %.3fx/%.3fx, pulse rise %.4f us\n", metrics[9], metrics[10], metrics[11]);
    std::printf("FFT amplitude error Hann/FlatTop %+.6f/%+.6f dB, SNR %.2f THD %.2f SFDR %.2f dB, ENOB %.3f\n",
                metrics[12], metrics[13], metrics[14], metrics[15], metrics[16], metrics[17]);
    std::printf("16-tap sinc RMS error Lanczos/Blackman %.5f/%.5f ADC codes\n", metrics[18], metrics[19]);
}
