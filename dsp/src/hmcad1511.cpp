#include "hmcad1511.hpp"

#include <cmath>

namespace freescope::dsp {

namespace {
constexpr double kFullScaleVolts = 1.0;   /* +-1 V differential at 1x */
}

std::size_t coreForSample(AdcMode mode, std::size_t channel, SampleIndex sample)
{
    const auto phase = static_cast<std::size_t>(sample & 3);
    switch(mode) {
        case AdcMode::Single: return phase;
        case AdcMode::Dual: return 2 * channel + (phase & 1u);
        case AdcMode::Quad: return channel;
    }
    return 0;
}

LaneSlot laneSlot(AdcMode mode, std::size_t lane)
{
    /* Lane 2c carries core c's first sample of the frame, lane 2c+1 its second. */
    const auto core = static_cast<std::uint8_t>(lane / 2);
    const auto sub = static_cast<std::uint8_t>(lane % 2);
    switch(mode) {
        case AdcMode::Single: return {0, static_cast<std::uint8_t>(sub * 4 + core)};
        case AdcMode::Dual: return {static_cast<std::uint8_t>(core / 2), static_cast<std::uint8_t>(sub * 2 + core % 2)};
        case AdcMode::Quad: return {core, sub};
    }
    return {0, 0};
}

void Hmcad1511Model::configure(const AdcConfig& config)
{
    config_ = config;
    config_.coarseGainIndex = clampValue(config_.coarseGainIndex, 0, static_cast<int>(kCoarseGainTable.size()) - 1);
    lsbVolts_ = kFullScaleVolts / 128.0 / coarseGain();
    rng_.reseed(config_.seed);

    /* Decision levels: code k occupies [k - 0.5 + d_k, k + 0.5 + d_{k+1}). */
    Rng dnl(config_.seed ^ 0x3C6EF372FE94F82Bull);
    for(int code = kCodeMin; code <= kCodeMax; ++code) {
        double displacement = 0.0;
        if(config_.dnlRmsLsb > 0.0) {
            displacement = clampValue(config_.dnlRmsLsb * dnl.gaussian(), -0.45, 0.45);
        }
        lowerBoundary_[static_cast<std::size_t>(code + 128)] = static_cast<float>(code - 0.5 + displacement);
    }
}

double Hmcad1511Model::coarseGain() const
{
    return kCoarseGainTable[static_cast<std::size_t>(config_.coarseGainIndex)];
}

int Hmcad1511Model::quantize(double x) const
{
    if(!(x > -1e9 && x < 1e9)) {
        return x > 0.0 ? kCodeMax : kCodeMin;
    }
    int code = clampValue(static_cast<int>(std::floor(x + 0.5)), kCodeMin, kCodeMax);
    if(config_.dnlRmsLsb > 0.0) {
        while(code > kCodeMin && x < static_cast<double>(lowerBoundary_[static_cast<std::size_t>(code + 128)])) {
            --code;
        }
        while(code < kCodeMax && x >= static_cast<double>(lowerBoundary_[static_cast<std::size_t>(code + 129)])) {
            ++code;
        }
    }
    return code;
}

std::uint8_t Hmcad1511Model::encode(int code) const
{
    const int clipped = clampValue(code, kCodeMin, kCodeMax);
    return config_.twosComplement ? static_cast<std::uint8_t>(clipped & 0xFF)
                                  : static_cast<std::uint8_t>(clipped + 128);
}

int Hmcad1511Model::decode(std::uint8_t raw, bool twosComplement)
{
    const int value = raw;
    if(!twosComplement) return value - 128;
    return value < 128 ? value : value - 256;
}

std::uint8_t Hmcad1511Model::patternByte(SampleIndex sample) const
{
    switch(config_.pattern) {
        case AdcTestPattern::Ramp: return static_cast<std::uint8_t>(sample & 0xFF);
        case AdcTestPattern::Deskew: return kDeskewPattern;
        case AdcTestPattern::Sync: return kSyncPattern;
        case AdcTestPattern::Custom: return config_.customPattern;
        case AdcTestPattern::Off: break;
    }
    return 0;
}

void Hmcad1511Model::convert(std::size_t channel, SampleIndex n0, const double* analog, std::size_t oversample,
                             double analogDt, std::size_t count, std::uint8_t* raw)
{
    if(config_.pattern != AdcTestPattern::Off) {
        for(std::size_t k = 0; k < count; ++k) {
            raw[k] = patternByte(n0 + static_cast<SampleIndex>(k));
        }
        return;
    }
    const double inverseLsb = 1.0 / lsbVolts_;
    const double lastPoint = static_cast<double>(count * oversample);
    const double bow = config_.inlBowLsb;
    for(std::size_t k = 0; k < count; ++k) {
        const SampleIndex n = n0 + static_cast<SampleIndex>(k);
        const AdcCoreError& error = config_.cores[coreForSample(config_.mode, channel, n)];
        double delta = error.skewSeconds;
        if(config_.apertureJitterRmsSeconds > 0.0) {
            delta += config_.apertureJitterRmsSeconds * rng_.gaussian();
        }
        /* Skew and jitter are far below one oversample step, so linear interpolation is exact enough. */
        const double position = clampValue(static_cast<double>(k * oversample) + delta / analogDt, -1.0, lastPoint);
        double base = std::floor(position);
        if(base >= lastPoint) {
            base = lastPoint - 1.0;
        }
        const double frac = position - base;
        const auto index = static_cast<std::ptrdiff_t>(base);
        const double v = analog[index] + (analog[index + 1] - analog[index]) * frac;

        double x = v * (1.0 + error.gainError) * inverseLsb + error.offsetLsb;
        if(bow != 0.0) {
            const double u = clampValue(x / 128.0, -1.0, 1.0);
            x += bow * (1.0 - u * u);
        }
        if(config_.noiseRmsLsb > 0.0) {
            x += config_.noiseRmsLsb * rng_.gaussian();
        }
        raw[k] = encode(quantize(x));
    }
}

/* ---------------------------------------------------------------- LVDS --- */

void packFrames(AdcMode mode, const std::uint8_t* const* channelRaw, std::size_t frames, LvdsFrame* out)
{
    const std::size_t perFrame = samplesPerFrame(mode);
    for(std::size_t f = 0; f < frames; ++f) {
        for(std::size_t lane = 0; lane < kLvdsLanes; ++lane) {
            const LaneSlot slot = laneSlot(mode, lane);
            out[f].lane[lane] = channelRaw[slot.channel][f * perFrame + slot.offset];
        }
    }
}

void unpackFrames(AdcMode mode, const LvdsFrame* frames, std::size_t count, std::uint8_t* const* channelRaw)
{
    const std::size_t perFrame = samplesPerFrame(mode);
    for(std::size_t f = 0; f < count; ++f) {
        for(std::size_t lane = 0; lane < kLvdsLanes; ++lane) {
            const LaneSlot slot = laneSlot(mode, lane);
            channelRaw[slot.channel][f * perFrame + slot.offset] = frames[f].lane[lane];
        }
    }
}

void LvdsLink::configure(const std::array<LvdsLaneSkew, kLvdsLanes>& skew)
{
    skew_ = skew;
    reset();
}

void LvdsLink::transmit(const LvdsFrame* in, std::size_t count, LvdsFrame* out)
{
    for(std::size_t f = 0; f < count; ++f) {
        for(std::size_t lane = 0; lane < kLvdsLanes; ++lane) {
            const unsigned window = (static_cast<unsigned>(previous_.lane[lane]) << 8) | in[f].lane[lane];
            auto word = static_cast<std::uint8_t>((window >> (skew_[lane].bitDelay & 7u)) & 0xFFu);
            if(skew_[lane].inverted) {
                word = static_cast<std::uint8_t>(~word);
            }
            out[f].lane[lane] = word;
        }
        previous_ = in[f];
    }
}

void LvdsReceiver::configure(const std::array<LvdsLaneAlign, kLvdsLanes>& align)
{
    align_ = align;
    reset();
}

namespace {
std::uint8_t alignWord(std::uint8_t previous, std::uint8_t current, LvdsLaneAlign align)
{
    const unsigned window = (static_cast<unsigned>(previous) << 8) | current;
    auto word = static_cast<std::uint8_t>((window >> (8u - (align.bitslip & 7u))) & 0xFFu);
    return align.invert ? static_cast<std::uint8_t>(~word) : word;
}
} // namespace

void LvdsReceiver::receive(const LvdsFrame* in, std::size_t count, LvdsFrame* out)
{
    for(std::size_t f = 0; f < count; ++f) {
        for(std::size_t lane = 0; lane < kLvdsLanes; ++lane) {
            out[f].lane[lane] = alignWord(previous_.lane[lane], in[f].lane[lane], align_[lane]);
        }
        previous_ = in[f];
    }
}

LvdsTrainingResult trainLvds(AdcMode mode, const LvdsFrame* syncFrames, std::size_t syncCount,
                             const LvdsFrame* rampFrames, std::size_t rampCount)
{
    LvdsTrainingResult result;
    if(!syncFrames || !rampFrames || syncCount < 3 || rampCount < 3) {
        result.laneFailMask = 0xFF;
        return result;
    }
    const auto step = static_cast<std::uint8_t>(samplesPerFrame(mode));
    std::array<std::uint8_t, kLvdsLanes> firstRampWord{};
    for(std::size_t lane = 0; lane < kLvdsLanes; ++lane) {
        int solutions = 0;
        for(std::uint8_t slip = 0; slip < 8; ++slip) {
            for(int inv = 0; inv < 2; ++inv) {
                const LvdsLaneAlign candidate{slip, inv != 0};
                bool syncOk = true;
                for(std::size_t f = 1; f < syncCount && syncOk; ++f) {
                    syncOk = alignWord(syncFrames[f - 1].lane[lane], syncFrames[f].lane[lane], candidate) == kSyncPattern;
                }
                if(!syncOk) {
                    continue;
                }
                bool rampOk = true;
                std::uint8_t previousWord = alignWord(rampFrames[0].lane[lane], rampFrames[1].lane[lane], candidate);
                const std::uint8_t first = previousWord;
                for(std::size_t f = 2; f < rampCount && rampOk; ++f) {
                    const std::uint8_t word = alignWord(rampFrames[f - 1].lane[lane], rampFrames[f].lane[lane], candidate);
                    rampOk = static_cast<std::uint8_t>(word - previousWord) == step;
                    previousWord = word;
                }
                if(rampOk) {
                    ++solutions;
                    result.align[lane] = candidate;
                    firstRampWord[lane] = first;
                }
            }
        }
        if(solutions != 1) {
            result.laneFailMask = static_cast<std::uint8_t>(result.laneFailMask | (1u << lane));
        }
    }
    result.ok = result.laneFailMask == 0;
    if(result.ok) {
        /* Within one frame, the ramp value of a lane is base + slot offset (+ channel frame base). */
        result.laneOrderOk = true;
        std::array<int, kMaxChannels> base{{-1, -1, -1, -1}};
        for(std::size_t lane = 0; lane < kLvdsLanes; ++lane) {
            const LaneSlot slot = laneSlot(mode, lane);
            const int value = static_cast<std::uint8_t>(firstRampWord[lane] - slot.offset);
            if(base[slot.channel] < 0) {
                base[slot.channel] = value;
            }
            else if(base[slot.channel] != value) {
                result.laneOrderOk = false;
            }
        }
    }
    return result;
}

} // namespace freescope::dsp
