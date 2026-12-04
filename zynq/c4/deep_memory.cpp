#include "deep_memory.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

namespace freescope::c4 {
namespace {

constexpr double kMaxAdcRateHz = 250.0e6;
constexpr double kMinAdcRateHz = 100.0;
constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPow32 = 4294967296.0;
constexpr double kTwoPow64 = 18446744073709551616.0;
constexpr std::size_t kLutSize = 4096u;
constexpr std::uint32_t kLutMask = static_cast<std::uint32_t>(kLutSize - 1u);

std::int16_t g_sinLut[kLutSize];
std::int16_t g_sqLut[kLutSize];
std::int16_t g_pulseLut[kLutSize];
bool g_sinLutInit = false;

void ensureSinLut()
{
    if(g_sinLutInit) {
        return;
    }
    auto smoothEdge = [](double u, double duty, double edgeFrac) -> double {
        /* Exact raised-cosine finite-rise/fall edge centered at u = 0 (rising) and u = duty (falling). */
        const double halfE = 0.5 * edgeFrac;
        auto distWrap = [](double a, double b) {
            double d = a - b;
            if(d > 0.5) d -= 1.0;
            if(d < -0.5) d += 1.0;
            return d;
        };
        const double dRise = distWrap(u, 0.0);
        if(std::fabs(dRise) < halfE) {
            return std::sin((dRise / halfE) * (0.5 * kPi));
        }
        const double dFall = distWrap(u, duty);
        if(std::fabs(dFall) < halfE) {
            return -std::sin((dFall / halfE) * (0.5 * kPi));
        }
        return (u < duty) ? 1.0 : -1.0;
    };
    for(std::size_t i = 0; i < kLutSize; ++i) {
        const double u = static_cast<double>(i) / static_cast<double>(kLutSize);
        const double angle = 2.0 * kPi * u;
        const long vs = std::lround(std::sin(angle) * 32767.0);
        const long vq = std::lround(smoothEdge(u, 0.50, 0.006) * 32767.0);
        const long vp = std::lround(smoothEdge(u, 0.22, 0.003) * 32767.0);
        g_sinLut[i] = static_cast<std::int16_t>(std::clamp<long>(vs, -32767L, 32767L));
        g_sqLut[i] = static_cast<std::int16_t>(std::clamp<long>(vq, -32767L, 32767L));
        g_pulseLut[i] = static_cast<std::int16_t>(std::clamp<long>(vp, -32767L, 32767L));
    }
    g_sinLutInit = true;
}

double estimateFullRateFrequency(const std::int16_t* raw, std::size_t count, double fs,
                                 std::int16_t lo, std::int16_t hi)
{
    if(raw == nullptr || count < 4u || fs <= 0.0) {
        return 0.0;
    }
    const double span = static_cast<double>(hi) - static_cast<double>(lo);
    if(span < 128.0) {
        return 0.0;
    }
    const double mid = 0.5 * (static_cast<double>(lo) + static_cast<double>(hi));
    const double hyst = std::max(32.0, span * 0.05);
    /* Scan a contiguous full-rate window of up to 131,072 samples around midpoint
       (zero stride aliasing), expanding to full record if < 2 cycles appear in window. */
    const std::size_t winLen = std::min<std::size_t>(count, 131072u);
    const std::size_t start = (count - winLen) / 2u;
    const std::size_t end = start + winLen;

    auto scanRange = [&](std::size_t a, std::size_t b) -> double {
        bool armed = false;
        double firstCross = -1.0;
        double lastCross = -1.0;
        std::size_t periods = 0u;
        double prev = static_cast<double>(raw[a]);
        if(prev <= mid - hyst) armed = true;
        for(std::size_t i = a + 1u; i < b; ++i) {
            const double cur = static_cast<double>(raw[i]);
            if(!armed) {
                if(cur <= mid - hyst) armed = true;
            }
            else if(cur >= mid + hyst) {
                double frac = 0.0;
                if(cur > prev) {
                    frac = std::clamp((mid - prev) / (cur - prev), 0.0, 1.0);
                }
                const double pos = static_cast<double>(i - 1u) + frac;
                if(firstCross < 0.0) {
                    firstCross = pos;
                }
                else {
                    ++periods;
                }
                lastCross = pos;
                armed = false;
            }
            prev = cur;
        }
        if(periods > 0u && lastCross > firstCross) {
            const double avgPeriodSamples = (lastCross - firstCross) / static_cast<double>(periods);
            if(avgPeriodSamples > 0.0) {
                return fs / avgPeriodSamples;
            }
        }
        return 0.0;
    };

    double f = scanRange(start, end);
    if(f <= 0.0 && winLen < count) {
        f = scanRange(0u, count);
    }
    return f;
}

DeepMemoryPool g_deepPool;

} // namespace

bool DeepMemoryPool::attach(DeepMemoryStorage* bankA, DeepMemoryStorage* bankB)
{
    banks_[0] = bankA;
    banks_[1] = bankB;
    activeBank_ = 0u;
    activeCount_ = 0u;
    revision_ = 0u;
    view_ = {};
    staging_ = {};
    return banks_[0] != nullptr;
}

double DeepMemoryPool::computeSampleRateHz(std::size_t sampleCount, double secondsPerDivision,
                                           double maxSampleRateHz)
{
    const double cap = (std::isfinite(maxSampleRateHz) && maxSampleRateHz >= kMinAdcRateHz)
                           ? std::clamp(maxSampleRateHz, kMinAdcRateHz, 1.0e9)
                           : kMaxAdcRateHz;
    if(sampleCount < 2u || !std::isfinite(secondsPerDivision) || secondsPerDivision <= 0.0) {
        return cap;
    }
    const double screenSpan = 10.0 * secondsPerDivision;
    const double desired = static_cast<double>(sampleCount) / screenSpan;
    if(!std::isfinite(desired) || desired >= cap) {
        return cap;
    }
    if(desired < kMinAdcRateHz) {
        return kMinAdcRateHz;
    }
    /* Snap down to clean HMCAD1511 hardware divider ladder so displayed sample rate is deterministic. */
    static constexpr double kRates[] = {
        1.0e9, 500e6, 250e6, 200e6, 125e6, 100e6, 50e6, 25e6, 20e6, 10e6,
        5e6, 2.5e6, 2e6, 1e6, 500e3, 250e3, 200e3, 100e3,
        50e3, 25e3, 20e3, 10e3, 5e3, 2.5e3, 2e3, 1e3,
        500.0, 250.0, 200.0, 100.0,
    };
    for(const double r : kRates) {
        if(r <= cap * (1.0 + 1e-9) && r <= desired * (1.0 + 1e-9)) {
            return r;
        }
    }
    return kMinAdcRateHz;
}

void DeepMemoryPool::buildL2L3ForChannel(DeepMemoryStorage* storage, std::size_t ch, std::size_t count)
{
    if(storage == nullptr || ch >= kDeepChannels || count == 0u) {
        return;
    }
    const DeepMinMax* __restrict__ l1 = storage->l1[ch];
    const std::size_t l1Blocks = (count + kDeepL1Block - 1u) / kDeepL1Block;

    DeepMinMax* __restrict__ l2 = storage->l2[ch];
    const std::size_t l2Blocks = (l1Blocks + 15u) / 16u;
    for(std::size_t b = 0; b < l2Blocks; ++b) {
        const std::size_t start = b << 4;
        const std::size_t end = std::min(start + 16u, l1Blocks);
        std::int16_t lo = l1[start].lo;
        std::int16_t hi = l1[start].hi;
        for(std::size_t k = start + 1u; k < end; ++k) {
            if(l1[k].lo < lo) lo = l1[k].lo;
            if(l1[k].hi > hi) hi = l1[k].hi;
        }
        l2[b] = {lo, hi};
    }

    DeepMinMax* __restrict__ l3 = storage->l3[ch];
    const std::size_t l3Blocks = (l2Blocks + 15u) / 16u;
    for(std::size_t b = 0; b < l3Blocks; ++b) {
        const std::size_t start = b << 4;
        const std::size_t end = std::min(start + 16u, l2Blocks);
        std::int16_t lo = l2[start].lo;
        std::int16_t hi = l2[start].hi;
        for(std::size_t k = start + 1u; k < end; ++k) {
            if(l2[k].lo < lo) lo = l2[k].lo;
            if(l2[k].hi > hi) hi = l2[k].hi;
        }
        l3[b] = {lo, hi};
    }
}

void DeepMemoryPool::buildFullPyramidAndAgg(DeepMemoryStorage* storage, std::size_t ch,
                                            std::size_t count, double fs, double /*voltsPerCode*/,
                                            ChannelAgg& agg)
{
    agg = {};
    if(storage == nullptr || ch >= kDeepChannels || count == 0u) {
        return;
    }
    const std::int16_t* __restrict__ src = storage->raw[ch];
    DeepMinMax* __restrict__ l1 = storage->l1[ch];
    const std::size_t l1Blocks = (count + kDeepL1Block - 1u) / kDeepL1Block;
    const std::size_t fullL1 = count / kDeepL1Block;

    std::int16_t allLo = src[0];
    std::int16_t allHi = src[0];
    std::int64_t sumQ8 = 0;
    double sumSqQ8 = 0.0;

    for(std::size_t b = 0; b < fullL1; ++b) {
        const std::int16_t* p = src + (b << 4);
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        const int16x8_t v0 = vld1q_s16(p);
        const int16x8_t v1 = vld1q_s16(p + 8);
        const int16x8_t lo8 = vminq_s16(v0, v1);
        const int16x8_t hi8 = vmaxq_s16(v0, v1);
        int16x4_t lo4 = vmin_s16(vget_low_s16(lo8), vget_high_s16(lo8));
        int16x4_t hi4 = vmax_s16(vget_low_s16(hi8), vget_high_s16(hi8));
        lo4 = vpmin_s16(lo4, lo4);
        lo4 = vpmin_s16(lo4, lo4);
        hi4 = vpmax_s16(hi4, hi4);
        hi4 = vpmax_s16(hi4, hi4);
        const std::int16_t blo = vget_lane_s16(lo4, 0);
        const std::int16_t bhi = vget_lane_s16(hi4, 0);
        l1[b] = {blo, bhi};
        if(blo < allLo) allLo = blo;
        if(bhi > allHi) allHi = bhi;
        const int32x4_t s0 = vpaddlq_s16(v0);
        const int32x4_t s1 = vpaddlq_s16(v1);
        const int32x4_t s01 = vaddq_s32(s0, s1);
        const int64x2_t s64 = vpaddlq_s32(s01);
        sumQ8 += vgetq_lane_s64(s64, 0) + vgetq_lane_s64(s64, 1);
        std::int64_t bsq = 0;
        for(std::size_t k = 0u; k < kDeepL1Block; ++k) {
            const std::int64_t sv = static_cast<std::int64_t>(p[k]);
            bsq += sv * sv;
        }
        sumSqQ8 += static_cast<double>(bsq);
#else
        std::int16_t blo = p[0];
        std::int16_t bhi = p[0];
        std::int64_t bsum = 0;
        std::int64_t bsq = 0;
        for(std::size_t k = 0u; k < kDeepL1Block; ++k) {
            const std::int16_t v = p[k];
            if(v < blo) blo = v;
            if(v > bhi) bhi = v;
            bsum += v;
            bsq += static_cast<std::int64_t>(v) * static_cast<std::int64_t>(v);
        }
        l1[b] = {blo, bhi};
        if(blo < allLo) allLo = blo;
        if(bhi > allHi) allHi = bhi;
        sumQ8 += bsum;
        sumSqQ8 += static_cast<double>(bsq);
#endif
    }
    if(fullL1 < l1Blocks) {
        const std::size_t start = fullL1 << 4;
        std::int16_t blo = src[start];
        std::int16_t bhi = src[start];
        for(std::size_t i = start; i < count; ++i) {
            const std::int16_t v = src[i];
            if(v < blo) blo = v;
            if(v > bhi) bhi = v;
            sumQ8 += v;
            sumSqQ8 += static_cast<double>(v) * static_cast<double>(v);
        }
        l1[fullL1] = {blo, bhi};
        if(blo < allLo) allLo = blo;
        if(bhi > allHi) allHi = bhi;
    }

    buildL2L3ForChannel(storage, ch, count);
    agg.lo = allLo;
    agg.hi = allHi;
    agg.sumQ8 = sumQ8;
    agg.sumSqQ8 = sumSqQ8;
    agg.freqHz = estimateFullRateFrequency(src, count, fs, allLo, allHi);
}

void DeepMemoryPool::commitBank(std::size_t bankIndex, std::size_t count, double fs,
                                double voltsPerCode, std::uint64_t revision,
                                const ChannelAgg agg[kDeepChannels])
{
    DeepMemoryStorage* storage = banks_[bankIndex];
    if(storage == nullptr || count < 2u) {
        return;
    }
    activeBank_ = bankIndex;
    activeCount_ = count;
    sampleRateHz_ = fs;
    voltsPerCode_ = voltsPerCode;
    revision_ = revision;

    view_ = {};
    view_.channelCount = kDeepChannels;
    view_.triggerTimeSeconds = static_cast<double>(count / 2u) / fs;
    view_.revision = revision;
    const double q8ToVolts = voltsPerCode / 256.0;
    const double invCount = 1.0 / static_cast<double>(count);

    for(std::size_t ch = 0; ch < kDeepChannels; ++ch) {
        auto& cv = view_.channels[ch];
        cv.samples = storage->raw[ch];
        cv.maximumSamples = nullptr;
        cv.sampleCount = count;
        cv.firstSample = 0;
        cv.sampleRateHz = fs;
        cv.voltsPerCode = voltsPerCode;
        cv.offsetVolts = 0.0;

        const double vpp = (static_cast<double>(agg[ch].hi) - static_cast<double>(agg[ch].lo)) * q8ToVolts;
        const double meanV = static_cast<double>(agg[ch].sumQ8) * invCount * q8ToVolts;
        const double rmsV = std::sqrt(std::max(0.0, agg[ch].sumSqQ8 * invCount)) * q8ToVolts;
        cv.measurements = {agg[ch].freqHz, vpp, rmsV, meanV};
    }
}

bool DeepMemoryPool::loadRawAndBuild(std::size_t sampleCount, double sampleRateHz, double voltsPerCode,
                                     std::uint64_t revision)
{
    if(banks_[0] == nullptr || sampleCount < 2u || sampleCount > kDeepMaxSamples ||
       !std::isfinite(sampleRateHz) || sampleRateHz <= 0.0 ||
       !std::isfinite(voltsPerCode) || voltsPerCode <= 0.0) {
        return false;
    }
    staging_.active = false;
    const std::size_t targetBank = stagingBankIndex();
    DeepMemoryStorage* storage = banks_[targetBank];
    ChannelAgg agg[kDeepChannels]{};
    for(std::size_t ch = 0; ch < kDeepChannels; ++ch) {
        buildFullPyramidAndAgg(storage, ch, sampleCount, sampleRateHz, voltsPerCode, agg[ch]);
    }
    commitBank(targetBank, sampleCount, sampleRateHz, voltsPerCode, revision, agg);
    return true;
}

bool DeepMemoryPool::beginChunkedCapture(std::size_t sampleCount, double secondsPerDivision,
                                         std::uint64_t revision, const DeepTriggerConfig& trigger,
                                         double acquisitionClockSeconds)
{
    if(banks_[0] == nullptr || sampleCount < 2u || sampleCount > kDeepMaxSamples ||
       !std::isfinite(secondsPerDivision) || secondsPerDivision <= 0.0) {
        return false;
    }
    ensureSinLut();

    const double maxFs = (std::isfinite(trigger.maxSampleRateHz) && trigger.maxSampleRateHz >= 100.0)
                             ? std::clamp(trigger.maxSampleRateHz, 100.0, 1.0e9)
                             : 250.0e6;
    const double autoFs = computeSampleRateHz(sampleCount, secondsPerDivision, maxFs);
    const double fs = (std::isfinite(trigger.requestedSampleRateHz) && trigger.requestedSampleRateHz > 0.0)
                          ? std::clamp(trigger.requestedSampleRateHz, 100.0, maxFs)
                          : std::clamp(autoFs, 100.0, maxFs);
    constexpr double kVoltsPerCode = 2.0 / 256.0;
    constexpr double kQ8ToVolts = kVoltsPerCode / 256.0;
    constexpr std::int16_t kActualSinePeakQ8 = 13056; /* 51 * 256 Q8 = 398.4375 mV (8-bit HMCAD1511 code +-51) */
    constexpr std::int16_t kActualGlitchQ8 = 22938;   /* +0.7000 V glitch on C3 */
    constexpr double kActualSinePeakV = static_cast<double>(kActualSinePeakQ8) * kQ8ToVolts;
    constexpr double kActualGlitchV = static_cast<double>(kActualGlitchQ8) * kQ8ToVolts;
    /* Shared 4-channel BNC stimulus: C1 500kHz Sine, C2 800kHz Sine, C3 500kHz 50% Square, C4 250kHz 22% Pulse. */
    constexpr double kBaseRates[kDeepChannels] = {0.50e6, 0.80e6, 0.50e6, 0.25e6};
    constexpr double kPhaseInit[kDeepChannels] = {0.0, 0.13, 0.26, 0.39};

    const std::size_t trigCh = trigger.source < kDeepChannels ? trigger.source : 0u;
    const bool hasC3Glitch = trigger.injectDemoGlitch && (sampleCount >= 65536u);
    const double sigMinV = -kActualSinePeakV;
    const double sigMaxV = (trigCh == 2u && hasC3Glitch) ? kActualGlitchV : kActualSinePeakV;

    /* Keep simulated input signal frequencies physically fixed across timebase changes
       (like a real external signal generator connected to the BNC inputs). */
    std::uint64_t step64s[kDeepChannels]{};
    double exactFreqHz[kDeepChannels]{};
    for(std::size_t ch = 0; ch < kDeepChannels; ++ch) {
        const double freqHz = kBaseRates[ch];
        const double fracCycles = std::fmod(freqHz / fs, 1.0);
        const double stepHi = std::floor(fracCycles * kTwoPow32);
        const double stepLo = std::floor((fracCycles * kTwoPow32 - stepHi) * kTwoPow32);
        step64s[ch] = (static_cast<std::uint64_t>(stepHi) << 32) | static_cast<std::uint64_t>(stepLo);
        exactFreqHz[ch] = (freqHz < fs * 0.5) ? ((static_cast<double>(step64s[ch]) / kTwoPow64) * fs) : 0.0;
    }

    const double trigFreqHz = std::max(1e-6, exactFreqHz[trigCh]);
    const double trigPeriodSec = 1.0 / trigFreqHz;
    const double lo = std::min(trigger.lowerVolts, trigger.upperVolts);
    const double hi = std::max(trigger.lowerVolts, trigger.upperVolts);
    auto matchesDuration = [&](double duration) -> bool {
        if(!std::isfinite(duration) || !std::isfinite(trigger.pulseWidthSeconds) ||
           trigger.pulseWidthSeconds <= 0.0) {
            return false;
        }
        switch(trigger.pulseCondition) {
            case PulseCondition::Greater: return duration > trigger.pulseWidthSeconds;
            case PulseCondition::Less: return duration < trigger.pulseWidthSeconds;
            case PulseCondition::Equal:
                return std::fabs(duration - trigger.pulseWidthSeconds) <=
                       std::max(trigger.pulseWidthSeconds * 0.05, 1.0 / fs);
        }
        return false;
    };

    const bool isPulseWave = (trigCh >= 2u);
    const double pulseDuty = (trigCh == 2u) ? 0.50 : 0.22;
    const double pulseEdgeFrac = (trigCh == 2u) ? 0.006 : 0.003;
    auto pulseDeltaU = [&](double volts) -> double {
        const double norm = std::clamp(volts / kActualSinePeakV, -1.0, 1.0);
        return (std::asin(norm) / kPi) * pulseEdgeFrac;
    };

    bool qualified = false;
    bool trigOnGlitch = false;
    bool glitchTrailingEdge = false;
    double trigRad = 0.0;

    switch(trigger.type) {
        case TriggerType::Edge: {
            if(std::isfinite(trigger.levelVolts) &&
               trigger.levelVolts >= sigMinV && trigger.levelVolts <= sigMaxV) {
                qualified = true;
                if(trigCh == 2u && hasC3Glitch && trigger.levelVolts > kActualSinePeakV) {
                    trigOnGlitch = true;
                    glitchTrailingEdge = (trigger.slope == TriggerSlope::Falling);
                } else if(isPulseWave) {
                    const bool rising = (trigger.slope != TriggerSlope::Falling);
                    const double du = pulseDeltaU(trigger.levelVolts);
                    trigRad = 2.0 * kPi * (rising ? du : (pulseDuty - du));
                } else {
                    const double norm = std::clamp(trigger.levelVolts / kActualSinePeakV, -1.0, 1.0);
                    const bool rising = (trigger.slope != TriggerSlope::Falling);
                    trigRad = rising ? std::asin(norm) : (kPi - std::asin(norm));
                }
            }
            break;
        }
        case TriggerType::PulseWidth: {
            if(std::isfinite(trigger.levelVolts) &&
               trigger.levelVolts >= sigMinV && trigger.levelVolts <= sigMaxV) {
                if(trigCh == 2u && hasC3Glitch && trigger.levelVolts > kActualSinePeakV) {
                    const double glitchWidth = 2.0 / fs;
                    if(trigger.slope != TriggerSlope::Falling && matchesDuration(glitchWidth)) {
                        qualified = true;
                        trigOnGlitch = true;
                        glitchTrailingEdge = true; /* Pulse width confirms on trailing edge at gPos + 2. */
                    }
                } else if(isPulseWave) {
                    const double du = pulseDeltaU(trigger.levelVolts);
                    const double wPos = std::max(0.0, pulseDuty - 2.0 * du) * trigPeriodSec;
                    const double wNeg = std::max(0.0, trigPeriodSec - wPos);
                    const double radPosTrail = 2.0 * kPi * (pulseDuty - du);
                    const double radNegTrail = 2.0 * kPi * (1.0 + du);
                    if(trigger.slope == TriggerSlope::Rising) {
                        if(matchesDuration(wPos)) {
                            qualified = true;
                            trigRad = radPosTrail;
                        }
                    } else if(trigger.slope == TriggerSlope::Falling) {
                        if(matchesDuration(wNeg)) {
                            qualified = true;
                            trigRad = radNegTrail;
                        }
                    } else {
                        if(matchesDuration(wPos)) {
                            qualified = true;
                            trigRad = radPosTrail;
                        } else if(matchesDuration(wNeg)) {
                            qualified = true;
                            trigRad = radNegTrail;
                        }
                    }
                } else {
                    const double norm = std::clamp(trigger.levelVolts / kActualSinePeakV, -1.0, 1.0);
                    const double a = std::asin(norm);
                    const double wPos = (kPi - 2.0 * a) / (2.0 * kPi * trigFreqHz);
                    const double wNeg = std::max(0.0, trigPeriodSec - wPos);
                    if(trigger.slope == TriggerSlope::Rising) {
                        if(matchesDuration(wPos)) {
                            qualified = true;
                            trigRad = kPi - a;
                        }
                    } else if(trigger.slope == TriggerSlope::Falling) {
                        if(matchesDuration(wNeg)) {
                            qualified = true;
                            trigRad = 2.0 * kPi + a;
                        }
                    } else {
                        if(matchesDuration(wPos)) {
                            qualified = true;
                            trigRad = kPi - a;
                        } else if(matchesDuration(wNeg)) {
                            qualified = true;
                            trigRad = 2.0 * kPi + a;
                        }
                    }
                }
            }
            break;
        }
        case TriggerType::Runt: {
            if(std::isfinite(lo) && std::isfinite(hi) && hi > lo) {
                const bool posRunt = (-kActualSinePeakV < lo && kActualSinePeakV >= lo && kActualSinePeakV < hi);
                const bool negRunt = (kActualSinePeakV > hi && -kActualSinePeakV <= hi && -kActualSinePeakV > lo);
                if((trigger.slope == TriggerSlope::Rising || trigger.slope == TriggerSlope::Both) && posRunt) {
                    qualified = true;
                    trigRad = isPulseWave
                                  ? (2.0 * kPi * (pulseDuty - pulseDeltaU(lo)))
                                  : (kPi - std::asin(std::clamp(lo / kActualSinePeakV, -1.0, 1.0)));
                } else if((trigger.slope == TriggerSlope::Falling || trigger.slope == TriggerSlope::Both) && negRunt) {
                    qualified = true;
                    trigRad = isPulseWave
                                  ? (2.0 * kPi * (1.0 + pulseDeltaU(hi)))
                                  : (2.0 * kPi + std::asin(std::clamp(hi / kActualSinePeakV, -1.0, 1.0)));
                }
            }
            break;
        }
        case TriggerType::Window: {
            if(std::isfinite(lo) && std::isfinite(hi) && hi > lo) {
                const bool riseEnter = (-kActualSinePeakV < lo && kActualSinePeakV >= lo);
                const bool fallEnter = (kActualSinePeakV > hi && -kActualSinePeakV <= hi);
                const bool glitchEnter = (trigCh == 2u && hasC3Glitch &&
                                          lo > kActualSinePeakV &&
                                          kActualGlitchV >= lo && kActualGlitchV <= hi);
                if((trigger.slope == TriggerSlope::Rising || trigger.slope == TriggerSlope::Both) && riseEnter) {
                    qualified = true;
                    trigRad = isPulseWave
                                  ? (2.0 * kPi * pulseDeltaU(lo))
                                  : std::asin(std::clamp(lo / kActualSinePeakV, -1.0, 1.0));
                } else if((trigger.slope == TriggerSlope::Rising || trigger.slope == TriggerSlope::Both) && glitchEnter) {
                    qualified = true;
                    trigOnGlitch = true;
                    glitchTrailingEdge = false;
                } else if((trigger.slope == TriggerSlope::Falling || trigger.slope == TriggerSlope::Both) && fallEnter) {
                    qualified = true;
                    trigRad = isPulseWave
                                  ? (2.0 * kPi * (pulseDuty - pulseDeltaU(hi)))
                                  : (kPi - std::asin(std::clamp(hi / kActualSinePeakV, -1.0, 1.0)));
                }
            }
            break;
        }
        case TriggerType::SlewRate: {
            if(std::isfinite(lo) && std::isfinite(hi) && hi > lo &&
               lo >= -kActualSinePeakV && hi <= kActualSinePeakV) {
                const double aLo = std::asin(std::clamp(lo / kActualSinePeakV, -1.0, 1.0));
                const double aHi = std::asin(std::clamp(hi / kActualSinePeakV, -1.0, 1.0));
                const double dt = isPulseWave
                                      ? (((aHi - aLo) / kPi) * pulseEdgeFrac * trigPeriodSec)
                                      : ((aHi - aLo) / (2.0 * kPi * trigFreqHz));
                if(matchesDuration(dt)) {
                    qualified = true;
                    if(isPulseWave) {
                        trigRad = (trigger.slope == TriggerSlope::Falling)
                                      ? (2.0 * kPi * (pulseDuty - (aLo / kPi) * pulseEdgeFrac))
                                      : (2.0 * kPi * ((aHi / kPi) * pulseEdgeFrac));
                    } else {
                        trigRad = (trigger.slope == TriggerSlope::Falling) ? (kPi - aLo) : aHi;
                    }
                }
            }
            break;
        }
    }

    /* In Normal / Single capture modes, reject strictly when the configured trigger does not qualify. */
    if(!qualified && trigger.captureMode != CaptureMode::Auto) {
        return false;
    }

    staging_ = {};
    staging_.active = true;
    staging_.bankIndex = stagingBankIndex();
    staging_.targetCount = sampleCount;
    staging_.cursor = 0u;
    staging_.sampleRateHz = fs;
    staging_.voltsPerCode = kVoltsPerCode;
    staging_.revision = revision;
    staging_.injectGlitch = hasC3Glitch;
    /* Place C3 glitch at exact trigger midpoint: rising/window entry at mid, falling/pulse-close at mid-2
       so the 2-sample glitch [gPos, gPos+1] returns to baseline right at sample `mid`! */
    const std::size_t midIdx = sampleCount / 2u;
    if(trigOnGlitch) {
        staging_.glitchPos = (glitchTrailingEdge && midIdx >= 2u) ? (midIdx - 2u) : midIdx;
    } else {
        staging_.glitchPos = midIdx + (sampleCount / 8u);
    }

    const double trigCyclesAtMid = trigRad / (2.0 * kPi);
    const std::uint64_t mid = static_cast<std::uint64_t>(sampleCount / 2u);

    for(std::size_t ch = 0; ch < kDeepChannels; ++ch) {
        const std::uint64_t step64 = step64s[ch];
        staging_.phaseStep[ch] = step64;
        staging_.freqHz[ch] = exactFreqHz[ch];

        /* Derive midpoint phase from either qualified trigger crossing (for trigger channel) or
           persistent acquisition clock (for non-trigger channels or Auto free-run), then rewind `mid * step64`. */
        double midCycles = (ch == trigCh && qualified)
            ? trigCyclesAtMid
            : std::fmod(kPhaseInit[ch] + staging_.freqHz[ch] * acquisitionClockSeconds, 1.0);
        midCycles = std::fmod(midCycles, 1.0);
        if(midCycles < 0.0) midCycles += 1.0;
        const double mHi = std::floor(midCycles * kTwoPow32);
        const double mLo = std::floor((midCycles * kTwoPow32 - mHi) * kTwoPow32);
        const std::uint64_t midPhase64 =
            (static_cast<std::uint64_t>(mHi) << 32) | static_cast<std::uint64_t>(mLo);
        staging_.phase[ch] = midPhase64 - (mid * step64);
        staging_.agg[ch].lo = 32767;
        staging_.agg[ch].hi = -32768;
        staging_.agg[ch].sumQ8 = 0;
        staging_.agg[ch].sumSqQ8 = 0.0;
        staging_.agg[ch].freqHz = staging_.freqHz[ch];
        staging_.l2Lo[ch] = 32767;
        staging_.l2Hi[ch] = -32768;
        staging_.l3Lo[ch] = 32767;
        staging_.l3Hi[ch] = -32768;
    }
    return true;
}

bool DeepMemoryPool::beginChunkedCapture(std::size_t sampleCount, double secondsPerDivision,
                                         std::uint64_t revision, double triggerLevelVolts,
                                         bool triggerRising, std::size_t triggerSource,
                                         double acquisitionClockSeconds,
                                         CaptureMode captureMode)
{
    DeepTriggerConfig cfg{};
    cfg.type = TriggerType::Edge;
    cfg.slope = triggerRising ? TriggerSlope::Rising : TriggerSlope::Falling;
    cfg.levelVolts = triggerLevelVolts;
    cfg.source = triggerSource;
    cfg.captureMode = captureMode;
    return beginChunkedCapture(sampleCount, secondsPerDivision, revision, cfg, acquisitionClockSeconds);
}

bool DeepMemoryPool::stepChunkedCapture(std::size_t maxSamplesPerChannel)
{
    if(!staging_.active || banks_[staging_.bankIndex] == nullptr) {
        return false;
    }
    DeepMemoryStorage* storage = banks_[staging_.bankIndex];
    const std::size_t total = staging_.targetCount;
    const std::size_t start = staging_.cursor;
    /* Align chunk boundary to 16-sample L1 blocks unless reaching the end of the record. */
    std::size_t chunk = std::max<std::size_t>(kDeepL1Block, maxSamplesPerChannel);
    chunk = (chunk + kDeepL1Block - 1u) & ~(kDeepL1Block - 1u);
    const std::size_t end = std::min<std::size_t>(total, start + chunk);

    constexpr std::int32_t kAmpQ8 = 13056;    /* 51.00 LSB (0.3984 V peak -> 0.7969 Vpp) */
    constexpr std::int16_t kGlitchQ8 = 22938; /* +0.7000 V narrow glitch on C3 */

    for(std::size_t ch = 0; ch < kDeepChannels; ++ch) {
        const std::int16_t* __restrict__ lut = (ch == 2u) ? g_sqLut : ((ch == 3u) ? g_pulseLut : g_sinLut);
        std::uint32_t rng = static_cast<std::uint32_t>(
            (staging_.revision * 2654435761ULL) ^ ((ch + 1u) * 0x9E3779B9u) ^
            (static_cast<std::uint32_t>(start) * 0x85EBCA6Bu) ^ 0xA5A55A5Au);
        if(rng == 0u) rng = 0x15110001u;
        auto quantizeAdc8 = [&](std::int32_t idealQ8) -> std::int16_t {
            /* Fast symmetric triangular broadband thermal noise (~0.14 LSB rms, max +-0.35 LSB)
               followed by authentic HMCAD1511 8-bit integer ADC quantization (Q8 multiple of 256). */
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            const std::int32_t u1 = static_cast<std::int32_t>(rng & 0x3Fu);
            const std::int32_t u2 = static_cast<std::int32_t>((rng >> 6) & 0x3Fu);
            const std::int32_t dither = (u1 + u2 - 63); /* [-63, +63] Q8 (~+-0.25 LSB) */
            const std::int32_t rawQ8 = idealQ8 + dither;
            const std::int32_t code = (rawQ8 >= 0) ? ((rawQ8 + 128) >> 8) : -((-rawQ8 + 128) >> 8);
            return static_cast<std::int16_t>(std::clamp<std::int32_t>(code, -128, 127) << 8);
        };

        std::int16_t* __restrict__ dst = storage->raw[ch];
        DeepMinMax* __restrict__ l1 = storage->l1[ch];
        DeepMinMax* __restrict__ l2 = storage->l2[ch];
        DeepMinMax* __restrict__ l3 = storage->l3[ch];
        std::uint64_t phase = staging_.phase[ch];
        const std::uint64_t step = staging_.phaseStep[ch];
        auto& agg = staging_.agg[ch];
        std::int16_t l2Lo = staging_.l2Lo[ch];
        std::int16_t l2Hi = staging_.l2Hi[ch];
        std::int16_t l3Lo = staging_.l3Lo[ch];
        std::int16_t l3Hi = staging_.l3Hi[ch];
        const bool doGlitch = (ch == 2u) && staging_.injectGlitch;
        const std::size_t gPos = staging_.glitchPos;

        auto pushL1Block = [&](std::size_t l1Idx, std::int16_t blo, std::int16_t bhi, bool isFinal) {
            l1[l1Idx] = {blo, bhi};
            if(blo < agg.lo) agg.lo = blo;
            if(bhi > agg.hi) agg.hi = bhi;
            if(blo < l2Lo) l2Lo = blo;
            if(bhi > l2Hi) l2Hi = bhi;
            if((l1Idx & 15u) == 15u || isFinal) {
                const std::size_t l2Idx = l1Idx >> 4;
                l2[l2Idx] = {l2Lo, l2Hi};
                if(l2Lo < l3Lo) l3Lo = l2Lo;
                if(l2Hi > l3Hi) l3Hi = l2Hi;
                l2Lo = 32767;
                l2Hi = -32768;
                if((l2Idx & 15u) == 15u || isFinal) {
                    l3[l2Idx >> 4] = {l3Lo, l3Hi};
                    l3Lo = 32767;
                    l3Hi = -32768;
                }
            }
        };

        std::size_t i = start;
        while(i + kDeepL1Block <= end) {
            std::int16_t blo = 32767;
            std::int16_t bhi = -32768;
            std::int64_t bsum = 0;
            std::int64_t bsq = 0;
            for(std::size_t k = 0u; k < kDeepL1Block; ++k) {
                const std::size_t idx = i + k;
                const std::int32_t s = lut[static_cast<std::uint32_t>(phase >> 52) & kLutMask];
                std::int16_t val = quantizeAdc8((s * kAmpQ8) >> 15);
                if(doGlitch && (idx == gPos || idx == gPos + 1u)) {
                    val = kGlitchQ8;
                }
                dst[idx] = val;
                if(val < blo) blo = val;
                if(val > bhi) bhi = val;
                bsum += val;
                bsq += static_cast<std::int64_t>(val) * static_cast<std::int64_t>(val);
                phase += step;
            }
            agg.sumQ8 += bsum;
            agg.sumSqQ8 += static_cast<double>(bsq);
            const std::size_t nextI = i + kDeepL1Block;
            pushL1Block(i >> 4, blo, bhi, nextI == total);
            i = nextI;
        }
        if(i < end) {
            std::int16_t blo = 32767;
            std::int16_t bhi = -32768;
            for(; i < end; ++i) {
                const std::int32_t s = lut[static_cast<std::uint32_t>(phase >> 52) & kLutMask];
                std::int16_t val = quantizeAdc8((s * kAmpQ8) >> 15);
                if(doGlitch && (i == gPos || i == gPos + 1u)) {
                    val = kGlitchQ8;
                }
                dst[i] = val;
                if(val < blo) blo = val;
                if(val > bhi) bhi = val;
                agg.sumQ8 += val;
                agg.sumSqQ8 += static_cast<double>(val) * static_cast<double>(val);
                phase += step;
            }
            pushL1Block((end - 1u) >> 4, blo, bhi, end == total);
        }
        staging_.phase[ch] = phase;
        staging_.l2Lo[ch] = l2Lo;
        staging_.l2Hi[ch] = l2Hi;
        staging_.l3Lo[ch] = l3Lo;
        staging_.l3Hi[ch] = l3Hi;
    }

    staging_.cursor = end;
    if(end < total) {
        return false;
    }

    /* All L1, L2, and L3 pyramids were built inline — O(1) zero-loop atomic bank commit! */
    const std::size_t bankToCommit = staging_.bankIndex;
    const double fs = staging_.sampleRateHz;
    const double vpc = staging_.voltsPerCode;
    const std::uint64_t rev = staging_.revision;
    staging_.active = false;
    commitBank(bankToCommit, total, fs, vpc, rev, staging_.agg);
    return true;
}

bool DeepMemoryPool::captureSimulated(std::size_t sampleCount, double secondsPerDivision,
                                      std::uint64_t revision, const DeepTriggerConfig& trigger,
                                      double acquisitionClockSeconds)
{
    if(!beginChunkedCapture(sampleCount, secondsPerDivision, revision, trigger, acquisitionClockSeconds)) {
        return false;
    }
    return stepChunkedCapture(sampleCount);
}

bool DeepMemoryPool::captureSimulated(std::size_t sampleCount, double secondsPerDivision,
                                      std::uint64_t revision, double acquisitionClockSeconds,
                                      double triggerLevelVolts, bool triggerRising,
                                      std::size_t triggerSource, CaptureMode captureMode)
{
    if(!beginChunkedCapture(sampleCount, secondsPerDivision, revision, triggerLevelVolts,
                            triggerRising, triggerSource, acquisitionClockSeconds, captureMode)) {
        return false;
    }
    return stepChunkedCapture(sampleCount);
}

DeepMinMax DeepMemoryPool::queryMinMax(std::size_t ch, std::size_t first, std::size_t last) const
{
    const DeepMemoryStorage* storage = activeStorage();
    if(storage == nullptr || ch >= kDeepChannels || activeCount_ == 0u) {
        return {0, 0};
    }
    if(first >= activeCount_) first = activeCount_ - 1u;
    if(last >= activeCount_) last = activeCount_ - 1u;
    if(first > last) {
        std::swap(first, last);
    }

    const std::int16_t* __restrict__ raw = storage->raw[ch];
    const DeepMinMax* __restrict__ l1 = storage->l1[ch];
    const DeepMinMax* __restrict__ l2 = storage->l2[ch];
    const DeepMinMax* __restrict__ l3 = storage->l3[ch];

    std::int16_t lo = raw[first];
    std::int16_t hi = lo;
    std::size_t cur = first;

    while(cur <= last) {
        const std::size_t rem = last - cur + 1u;
        if((cur & (kDeepL3Block - 1u)) == 0u && rem >= kDeepL3Block &&
           (activeCount_ - cur) >= kDeepL3Block) {
            const DeepMinMax b = l3[cur >> 12];
            if(b.lo < lo) lo = b.lo;
            if(b.hi > hi) hi = b.hi;
            cur += kDeepL3Block;
        }
        else if((cur & (kDeepL2Block - 1u)) == 0u && rem >= kDeepL2Block &&
                (activeCount_ - cur) >= kDeepL2Block) {
            const DeepMinMax b = l2[cur >> 8];
            if(b.lo < lo) lo = b.lo;
            if(b.hi > hi) hi = b.hi;
            cur += kDeepL2Block;
        }
        else if((cur & (kDeepL1Block - 1u)) == 0u && rem >= kDeepL1Block &&
                (activeCount_ - cur) >= kDeepL1Block) {
            const DeepMinMax b = l1[cur >> 4];
            if(b.lo < lo) lo = b.lo;
            if(b.hi > hi) hi = b.hi;
            cur += kDeepL1Block;
        }
        else {
            const std::int16_t v = raw[cur];
            if(v < lo) lo = v;
            if(v > hi) hi = v;
            ++cur;
        }
    }
    return {lo, hi};
}

const std::int16_t* DeepMemoryPool::channelData(std::size_t ch) const
{
    const DeepMemoryStorage* storage = activeStorage();
    if(storage == nullptr || ch >= kDeepChannels) {
        return nullptr;
    }
    return storage->raw[ch];
}

std::int16_t* DeepMemoryPool::mutableChannelData(std::size_t ch)
{
    DeepMemoryStorage* storage = banks_[stagingBankIndex()];
    if(storage == nullptr || ch >= kDeepChannels) {
        return nullptr;
    }
    return storage->raw[ch];
}

bool DeepMemoryPool::ownsChannelPointer(std::size_t ch, const std::int16_t* ptr) const
{
    const DeepMemoryStorage* storage = activeStorage();
    return storage != nullptr && ch < kDeepChannels && ptr != nullptr && ptr == storage->raw[ch];
}

DeepMemoryPool& deepMemoryPool()
{
    return g_deepPool;
}

} // namespace freescope::c4
