#pragma once

/*
 * Continuous-time stimulus at the probe tip.  voltage(t) can be evaluated at
 * any time, in any order, so the front-end model can sample it on its own
 * oversampled grid.  Edge jitter is keyed by cycle index, so random access
 * stays deterministic.  Broadband noise is added by the front end, not here.
 */

#include "fsdsp_types.hpp"

#include <array>

namespace freescope::dsp {

enum class Shape : std::uint8_t { Dc, Sine, Square, Triangle, Sawtooth, Pulse };
enum class Modulation : std::uint8_t { None, Am, Fm, Chirp };

/* Additive trapezoid pulse: glitches, runts, dropouts, bursts. */
struct SignalEvent {
    double startSeconds = 0.0;    /* 50 % point of the leading edge */
    double widthSeconds = 0.0;    /* 50 % to 50 % */
    double amplitudeVolts = 0.0;  /* added to the waveform, negative for dips */
    double edgeSeconds = 0.0;     /* 10-90 % of the linear edges, 0 = ideal step */
    double repeatSeconds = 0.0;   /* 0 = single event */
};

constexpr std::size_t kMaxSignalEvents = 8;

struct SourceConfig {
    Shape shape = Shape::Sine;
    double frequencyHz = 1e6;
    double amplitudeVpp = 1.0;
    double offsetVolts = 0.0;
    double phaseCycles = 0.0;
    double dutyCycle = 0.5;              /* Pulse only, Square is fixed at 0.5 */
    double riseSeconds = 0.0;            /* 10-90 % of a linear edge (Square/Pulse) */
    double fallSeconds = 0.0;
    double edgeJitterRmsSeconds = 0.0;   /* random, independent per edge */
    Modulation modulation = Modulation::None;
    double modulationHz = 0.0;           /* AM/FM rate, Chirp: 1 / sweep duration */
    double modulationDepth = 0.0;        /* AM index, FM peak deviation in Hz, Chirp end frequency */
    std::uint64_t seed = 1;
    std::array<SignalEvent, kMaxSignalEvents> events{};
    std::size_t eventCount = 0;
};

class AnalogSource {
public:
    AnalogSource() { configure(SourceConfig{}); }
    explicit AnalogSource(const SourceConfig& config) { configure(config); }

    void configure(const SourceConfig& config);
    bool addEvent(const SignalEvent& event);
    const SourceConfig& config() const { return config_; }

    double voltage(double seconds) const;

    /* Reference values for tests and for AC-coupling priming. */
    double highVolts() const { return config_.offsetVolts + 0.5 * config_.amplitudeVpp; }
    double lowVolts() const { return config_.offsetVolts - 0.5 * config_.amplitudeVpp; }
    double meanVolts() const;

private:
    double phaseCycles(double seconds) const;
    double edgeLevel(double cycles) const;
    double eventsAt(double seconds) const;

    SourceConfig config_;
    double riseCycles_ = 0.0;
    double fallCycles_ = 0.0;
    double jitterCycles_ = 0.0;
    double duty_ = 0.5;
    std::uint64_t jitterKey_ = 0;
};

} // namespace freescope::dsp
