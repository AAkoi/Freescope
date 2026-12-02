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
bool g_sinLutInit = false;

void ensureSinLut()
{
    if(g_sinLutInit) {
        return;
    }
    for(std::size_t i = 0; i < kLutSize; ++i) {
        const double angle = (2.0 * kPi * static_cast<double>(i)) / static_cast<double>(kLutSize);
        const long v = std::lround(std::sin(angle) * 32767.0);
        g_sinLut[i] = static_cast<std::int16_t>(std::clamp<long>(v, -32767L, 32767L));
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

double DeepMemoryPool::computeSampleRateHz(std::size_t sampleCount, double secondsPerDivision)
{
    if(sampleCount < 2u || !std::isfinite(secondsPerDivision) || secondsPerDivision <= 0.0) {
        return kMaxAdcRateHz;
    }
    const double screenSpan = 10.0 * secondsPerDivision;
    const double desired = static_cast<double>(sampleCount) / screenSpan;
    if(!std::isfinite(desired) || desired >= kMaxAdcRateHz) {
        return kMaxAdcRateHz;
    }
    if(desired < kMinAdcRateHz) {
        return kMinAdcRateHz;
    }
    return desired;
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
                                         std::uint64_t revision, double triggerLevelVolts,
                                         bool triggerRising, std::size_t triggerSource,
                                         double acquisitionClockSeconds,
                                         CaptureMode captureMode)
{
    if(banks_[0] == nullptr || sampleCount < 2u || sampleCount > kDeepMaxSamples ||
       !std::isfinite(secondsPerDivision) || secondsPerDivision <= 0.0) {
        return false;
    }
    ensureSinLut();

    const double fs = computeSampleRateHz(sampleCount, secondsPerDivision);
    const double screenSpan = 10.0 * secondsPerDivision;
    constexpr double kVoltsPerCode = 2.0 / 256.0;
    constexpr double kQ8ToVolts = kVoltsPerCode / 256.0;
    constexpr std::int16_t kActualSinePeakQ8 = 13106; /* (32767 * 13107) >> 15 */
    constexpr std::int16_t kActualGlitchQ8 = 22938;   /* +0.7000 V glitch on C3 */
    constexpr double kActualSinePeakV = static_cast<double>(kActualSinePeakQ8) * kQ8ToVolts;
    constexpr double kActualGlitchV = static_cast<double>(kActualGlitchQ8) * kQ8ToVolts;
    constexpr double kBaseRates[kDeepChannels] = {0.50e6, 0.80e6, 1.25e6, 2.00e6};
    constexpr double kSlowCycles[kDeepChannels] = {5.0, 8.0, 12.5, 20.0};
    constexpr double kPhaseInit[kDeepChannels] = {0.0, 0.13, 0.26, 0.39};

    const std::size_t trigCh = triggerSource < kDeepChannels ? triggerSource : 0u;
    const bool hasC3Glitch = (sampleCount >= 65536u);
    const double sigMinV = -kActualSinePeakV;
    const double sigMaxV = (trigCh == 2u && hasC3Glitch) ? kActualGlitchV : kActualSinePeakV;
    /* In Normal / Single capture modes, gate capture strictly on the exact quantized signal swing. */
    if(captureMode != CaptureMode::Auto &&
       (!std::isfinite(triggerLevelVolts) || triggerLevelVolts < sigMinV || triggerLevelVolts > sigMaxV)) {
        return false;
    }

    const bool trigOnGlitch = (trigCh == 2u && hasC3Glitch && triggerLevelVolts > kActualSinePeakV);

    staging_ = {};
    staging_.active = true;
    staging_.bankIndex = stagingBankIndex();
    staging_.targetCount = sampleCount;
    staging_.cursor = 0u;
    staging_.sampleRateHz = fs;
    staging_.voltsPerCode = kVoltsPerCode;
    staging_.revision = revision;
    staging_.injectGlitch = hasC3Glitch;
    /* Place C3 glitch directly at midpoint when triggering on the glitch so triggerTimeSeconds matches! */
    staging_.glitchPos = trigOnGlitch ? (sampleCount / 2u) : ((sampleCount / 2u) + (sampleCount / 8u));

    /* Align the trigger source channel to cross triggerLevelVolts at midpoint (`mid`) with the
       requested slope (rising or falling), using exact 64-bit Q32.32 phase increments so
       frequency and midpoint phase stay exact even at 1 Hz / 2 MSa/s. */
    const double normTrig = std::clamp(triggerLevelVolts / kActualSinePeakV, -0.95, 0.95);
    const double trigRad = triggerRising ? std::asin(normTrig) : (kPi - std::asin(normTrig));
    const double trigCyclesAtMid = trigRad / (2.0 * kPi);
    const std::uint64_t mid = static_cast<std::uint64_t>(sampleCount / 2u);

    for(std::size_t ch = 0; ch < kDeepChannels; ++ch) {
        double freqHz = kBaseRates[ch];
        if(freqHz > fs * 0.125 || screenSpan > 20.0e-6) {
            freqHz = kSlowCycles[ch] / screenSpan;
            if(freqHz > fs * 0.20) {
                freqHz = fs * 0.20;
            }
        }
        const double cyclesPerSample = freqHz / fs;
        /* Exact 64-bit Q32.32 fixed-point step (frequency resolution < 10^-9 Hz at 2 MS/s). */
        const double stepHi = std::floor(cyclesPerSample * kTwoPow32);
        const double stepLo = std::floor((cyclesPerSample * kTwoPow32 - stepHi) * kTwoPow32);
        const std::uint64_t step64 =
            (static_cast<std::uint64_t>(stepHi) << 32) | static_cast<std::uint64_t>(stepLo);
        staging_.phaseStep[ch] = step64;
        staging_.freqHz[ch] = (static_cast<double>(step64) / kTwoPow64) * fs;

        /* Derive midpoint phase from either trigger crossing (for trigger channel) or persistent
           acquisition clock (for non-trigger channels), then rewind exactly `mid * step64`. */
        double midCycles = (ch == trigCh)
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

    constexpr std::int32_t kAmpQ8 = 13107;    /* 0.40 V peak -> 0.80 Vpp */
    constexpr std::int16_t kGlitchQ8 = 22938; /* +0.70 V narrow glitch on C3 */

    for(std::size_t ch = 0; ch < kDeepChannels; ++ch) {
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
                const std::int32_t s = g_sinLut[static_cast<std::uint32_t>(phase >> 52) & kLutMask];
                std::int16_t val = static_cast<std::int16_t>((s * kAmpQ8) >> 15);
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
                const std::int32_t s = g_sinLut[static_cast<std::uint32_t>(phase >> 52) & kLutMask];
                std::int16_t val = static_cast<std::int16_t>((s * kAmpQ8) >> 15);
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
