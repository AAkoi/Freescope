#pragma once

/*
 * HMCAD1511 behavioural model.
 *
 * Four 8-bit cores at clock/4 are interleaved: 1 channel at the full clock
 * (1 GSPS), 2 channels at clock/2 or 4 channels at clock/4.  Each core has its
 * own offset, gain and sampling-time error, which create the interleaving
 * spurs at fs/4 and fs/2 +- fin that the PL calibration has to remove.
 *
 * Output: 8 LVDS data lanes plus LCLK/FCLK (10 pairs).  One FCLK frame carries
 * one byte per lane, so a frame = 8 samples in single mode, 4 per channel in
 * dual mode and 2 per channel in quad mode.  At 1 GHz the frame rate is
 * 125 MHz, which is also the PL processing clock ("beat") used below.
 *
 * ASSUMPTIONS to check against the datasheet before RTL: the lane-to-core
 * table in laneSlot(), the test pattern codes and the coarse gain table.
 */

#include "fsdsp_rng.hpp"
#include "fsdsp_types.hpp"

#include <array>

namespace freescope::dsp {

enum class AdcMode : std::uint8_t { Single = 1, Dual = 2, Quad = 4 };
enum class AdcTestPattern : std::uint8_t { Off, Ramp, Deskew, Sync, Custom };

constexpr std::size_t kAdcCores = 4;
constexpr std::size_t kLvdsLanes = 8;
constexpr std::size_t kMaxChannels = 4;
constexpr std::uint8_t kDeskewPattern = 0xAA;
constexpr std::uint8_t kSyncPattern = 0xF0;
constexpr std::array<double, 14> kCoarseGainTable{{1.0, 1.25, 2.0, 2.5, 4.0, 5.0, 8.0, 10.0, 12.5, 16.0,
                                                   20.0, 25.0, 32.0, 50.0}};

struct AdcCoreError {
    double offsetLsb = 0.0;
    double gainError = 0.0;      /* fractional */
    double skewSeconds = 0.0;    /* sampling instant error */
};

struct AdcConfig {
    AdcMode mode = AdcMode::Single;
    double clockHz = 1e9;                 /* conversion clock = single-channel rate */
    std::array<AdcCoreError, kAdcCores> cores{};
    double noiseRmsLsb = 0.25;
    double apertureJitterRmsSeconds = 0.0;
    double inlBowLsb = 0.0;               /* parabolic INL, 0 at the rails */
    double dnlRmsLsb = 0.0;               /* random code-boundary displacement */
    int coarseGainIndex = 0;
    bool twosComplement = false;
    AdcTestPattern pattern = AdcTestPattern::Off;
    std::uint8_t customPattern = 0;
    std::uint64_t seed = 11;
};

constexpr std::size_t channelCount(AdcMode mode) { return static_cast<std::size_t>(mode); }
constexpr std::size_t samplesPerFrame(AdcMode mode) { return kLvdsLanes / channelCount(mode); }
inline double channelSampleRate(const AdcConfig& config)
{
    return config.clockHz / static_cast<double>(channelCount(config.mode));
}
std::size_t coreForSample(AdcMode mode, std::size_t channel, SampleIndex sample);

struct LaneSlot {
    std::uint8_t channel;
    std::uint8_t offset;   /* sample position inside the frame for that channel */
};
LaneSlot laneSlot(AdcMode mode, std::size_t lane);

class Hmcad1511Model {
public:
    void configure(const AdcConfig& config);
    const AdcConfig& config() const { return config_; }

    std::size_t channels() const { return channelCount(config_.mode); }
    double sampleRate() const { return channelSampleRate(config_); }
    double coarseGain() const;
    double lsbVolts() const { return lsbVolts_; }    /* ADC input volts per code */

    /*
     * Convert `count` samples of one channel starting at sample n0.
     * `analog` points at the oversampled ADC-input voltage aligned with sample
     * n0; analog[-1] .. analog[count * oversample] must be readable.
     */
    void convert(std::size_t channel, SampleIndex n0, const double* analog, std::size_t oversample,
                 double analogDt, std::size_t count, std::uint8_t* raw);

    int quantize(double codeValue) const;
    std::uint8_t encode(int code) const;
    static int decode(std::uint8_t raw, bool twosComplement);

private:
    std::uint8_t patternByte(SampleIndex sample) const;

    AdcConfig config_;
    double lsbVolts_ = 1.0 / 128.0;
    std::array<float, 256> lowerBoundary_{};   /* index code+128: lower decision level of code */
    Rng rng_;
};

/* ---------------------------------------------------------------- LVDS --- */

struct LvdsFrame {
    std::array<std::uint8_t, kLvdsLanes> lane{};
};

/* channelRaw[ch] holds frames * samplesPerFrame(mode) bytes. */
void packFrames(AdcMode mode, const std::uint8_t* const* channelRaw, std::size_t frames, LvdsFrame* out);
void unpackFrames(AdcMode mode, const LvdsFrame* frames, std::size_t count, std::uint8_t* const* channelRaw);

/* Board/IO impairment per lane: bit delay (0..7) and P/N swap. */
struct LvdsLaneSkew {
    std::uint8_t bitDelay = 0;
    bool inverted = false;
};

/* Receiver setting per lane: ISERDES bitslip and inversion. */
struct LvdsLaneAlign {
    std::uint8_t bitslip = 0;
    bool invert = false;
    bool operator==(const LvdsLaneAlign& other) const { return bitslip == other.bitslip && invert == other.invert; }
};

/* Serial wire, MSB first.  Delays each lane's bit stream by bitDelay bits. */
class LvdsLink {
public:
    void configure(const std::array<LvdsLaneSkew, kLvdsLanes>& skew);
    void reset() { previous_ = LvdsFrame{}; }
    void transmit(const LvdsFrame* in, std::size_t count, LvdsFrame* out);

private:
    std::array<LvdsLaneSkew, kLvdsLanes> skew_{};
    LvdsFrame previous_;
};

/* ISERDES + bitslip.  One frame of latency: out[f] is the word sent in frame f-1. */
class LvdsReceiver {
public:
    void configure(const std::array<LvdsLaneAlign, kLvdsLanes>& align);
    void reset() { previous_ = LvdsFrame{}; }
    void receive(const LvdsFrame* in, std::size_t count, LvdsFrame* out);

private:
    std::array<LvdsLaneAlign, kLvdsLanes> align_{};
    LvdsFrame previous_;
};

struct LvdsTrainingResult {
    bool ok = false;
    std::array<LvdsLaneAlign, kLvdsLanes> align{};
    std::uint8_t laneFailMask = 0;      /* lanes without a unique solution */
    bool laneOrderOk = false;           /* ramp offsets match laneSlot() */
};

/*
 * Bring-up training on captured, not yet aligned lane words:
 *   1. ADC sync pattern 0xF0: find bitslip/invert candidates per lane.
 *      0xF0 cannot tell "inverted" from "4-bit slip", so each lane has 2.
 *   2. ADC ramp pattern: keep the candidate whose words step by
 *      samplesPerFrame per frame, then check the lane-to-sample table.
 */
LvdsTrainingResult trainLvds(AdcMode mode, const LvdsFrame* syncFrames, std::size_t syncCount,
                             const LvdsFrame* rampFrames, std::size_t rampCount);

} // namespace freescope::dsp
