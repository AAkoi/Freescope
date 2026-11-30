#pragma once

#include "fsdsp_types.hpp"

namespace freescope::dsp {

enum class Diagnostic : std::uint16_t {
    Ok = 0, ClippedHigh = 1, ClippedLow = 2, InsufficientData = 4,
    NoEdges = 8, InsufficientCycles = 16, LowAmplitude = 32
};

constexpr Diagnostic operator|(Diagnostic a, Diagnostic b)
{
    return static_cast<Diagnostic>(static_cast<unsigned>(a) | static_cast<unsigned>(b));
}

constexpr bool hasFlag(Diagnostic flags, Diagnostic flag)
{
    return (static_cast<unsigned>(flags) & static_cast<unsigned>(flag)) != 0u;
}

struct Measurement {
    double value = 0.0;
    bool valid = false;
};

struct WaveformView {
    Span<const std::int16_t> samples;
    VoltScale scale;
    double samplePeriodSeconds = 0.0;
    double startSeconds = 0.0;
};

struct MeasurementConfig {
    double lowFraction = 0.1;
    double highFraction = 0.9;
    double minimumAmplitudeCodes = 2.0;
    double edgeHysteresisFraction = 0.06;
};

struct StateLevels {
    double top = 0.0;
    double base = 0.0;
    bool bimodal = false;
};

StateLevels estimateStateLevels(WaveformView waveform);

struct Measurements {
    Diagnostic flags = Diagnostic::Ok;
    StateLevels levels;
    Measurement vmax, vmin, vpp, vtop, vbase, vamp, mean, cycleMean, rms, cycleRms, acRms;
    Measurement overshootPosPct, overshootNegPct, area, cycleArea;
    Measurement frequency, period, riseTime, fallTime, posWidth, negWidth, posDuty, negDuty, edgeCount;
};

Measurements measure(WaveformView waveform, const MeasurementConfig& config = {});

struct ChannelTiming {
    Diagnostic flags = Diagnostic::Ok;
    Measurement delay;
    Measurement phaseDegrees;
};

// B minus A. Periodic delays are wrapped to the nearest cycle of A.
ChannelTiming measureChannelTiming(WaveformView a, WaveformView b, bool rising = true,
                                   const MeasurementConfig& config = {});

class StatsAccumulator {
public:
    void add(double value);
    void reset() { *this = {}; }
    double current() const { return current_; }
    double mean() const { return mean_; }
    double min() const { return min_; }
    double max() const { return max_; }
    double stddev() const;
    std::uint64_t count() const { return count_; }
private:
    double current_ = 0.0, mean_ = 0.0, min_ = 0.0, max_ = 0.0, m2_ = 0.0;
    std::uint64_t count_ = 0;
};

enum class MathOperation : std::uint8_t { Add, Subtract, Multiply, Invert, Derivative, Integrate, MovingAverage };
// A and B are in volts. Output may exactly alias an input for pointwise and calculus operators.
bool waveformMath(MathOperation op, Span<const double> a, Span<const double> b,
                  double dt, Span<double> output, std::size_t movingPoints = 1);

struct AutoSetup {
    double voltsPerDivision = 0.0;
    double offsetVolts = 0.0;
    double secondsPerDivision = 0.0;
    double triggerLevelVolts = 0.0;
    bool valid = false;
};

AutoSetup estimateAutoSetup(WaveformView waveform, double verticalDivisions = 8.0,
                            double horizontalDivisions = 10.0);

} // namespace freescope::dsp
