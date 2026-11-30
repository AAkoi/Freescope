#pragma once

/*
 * Digital trigger: bit-accurate golden model of the PL trigger unit.
 *
 * The RTL sees `lanesPerBeat` calibrated samples per PL clock (8 at 1 GSPS,
 * 125 MHz).  The model processes samples one by one in the same order the
 * lane chain does inside one clock, so its decisions match the RTL exactly.
 * Each event carries the index of the first sample at/after the qualifying
 * crossing (RTL: beat counter * lanes + lane number, tagged at the comparator
 * stage and carried down the pipeline).  It becomes visible to the
 * acquisition controller `latencyBeats()` beats after the beat that holds it.
 *
 * Every trigger type runs at the full ADC rate, independent of the record
 * decimation, so narrow glitches are never missed at slow timebases.
 * Holdoff and arming live in the acquisition controller.
 */

#include "fsdsp_types.hpp"

namespace freescope::dsp {

enum class TriggerKind : std::uint8_t { Edge, Width, Runt, Window, Timeout, Interval, SlewRate };
enum class TriggerSlope : std::uint8_t { Rising, Falling, Either };
enum class TriggerPolarity : std::uint8_t { Positive, Negative, Either };
enum class TimeCondition : std::uint8_t { Less, Greater, Within, Outside };
enum class WindowCondition : std::uint8_t { Enter, Exit, StayInside, StayOutside };
enum class TriggerCoupling : std::uint8_t { Dc, HfReject, LfReject };

struct TriggerConfig {
    TriggerKind kind = TriggerKind::Edge;
    TriggerSlope slope = TriggerSlope::Rising;          /* Edge, Interval, SlewRate */
    TriggerPolarity polarity = TriggerPolarity::Positive; /* Width, Runt, Timeout */
    TimeCondition condition = TimeCondition::Less;
    WindowCondition window = WindowCondition::Enter;
    TriggerCoupling coupling = TriggerCoupling::Dc;
    int levelCode = 0;           /* Edge, Width, Timeout, Interval */
    int upperCode = 32;          /* Runt, Window, SlewRate */
    int lowerCode = -32;
    int hysteresisCodes = 2;     /* noise rejection band */
    SampleIndex timeA = 16;      /* samples: limit for Less/Greater, lower bound for Within/Outside,
                                    Timeout and Window stay time */
    SampleIndex timeB = 32;      /* upper bound for Within/Outside */
    bool runtWidthQualify = false;
};

struct TriggerEvent {
    SampleIndex index = 0;       /* first sample at or after the crossing (coupling delay removed) */
    SampleIndex visibleAt = 0;   /* first sample index at which the acquisition sees it */
    bool rising = true;
};

constexpr std::size_t kTriggerQueueCapacity = 64;
constexpr int kHfRejectTaps = 8;
constexpr int kLfRejectShift = 10;

class TriggerEngine {
public:
    void configure(const TriggerConfig& config, std::size_t lanesPerBeat, int extraLatencyBeats = 0);
    const TriggerConfig& config() const { return config_; }
    void reset();

    /* Samples must be contiguous across calls. */
    void process(SampleIndex n0, const std::int8_t* samples, std::size_t count);

    bool peek(TriggerEvent& event) const;
    bool pop(TriggerEvent& event);
    std::size_t pending() const { return count_; }
    std::uint64_t detected() const { return detected_; }
    std::uint64_t dropped() const { return dropped_; }

    int latencyBeats() const { return latencyBeats_; }
    std::size_t lanesPerBeat() const { return lanes_; }
    SampleIndex latencySamples() const { return static_cast<SampleIndex>(latencyBeats_ + 1) * static_cast<SampleIndex>(lanes_); }
    /* Pipeline depth of the RTL for this configuration (see docs/DESIGN.md). */
    static int pipelineLatencyBeats(const TriggerConfig& config);

private:
    /* Level with hysteresis for state based types: high at >= hi, low at < lo. */
    struct Schmitt {
        int high = 0;
        int low = 0;
        bool state = false;
        bool primed = false;
        int step(int x)
        {
            if(!primed) {
                state = x >= high;
                primed = true;
                return 0;
            }
            if(!state && x >= high) {
                state = true;
                return 1;
            }
            if(state && x < low) {
                state = false;
                return -1;
            }
            return 0;
        }
    };

    /* Edge trigger: arm beyond level -/+ hysteresis, fire when the level is reached. */
    struct EdgeDetector {
        int level = 0;
        int hysteresis = 0;
        bool rising = true;
        bool armed = false;
        bool step(int x)
        {
            if(rising) {
                if(x < level - hysteresis) {
                    armed = true;
                }
                else if(armed && x >= level) {
                    armed = false;
                    return true;
                }
            }
            else {
                if(x > level + hysteresis) {
                    armed = true;
                }
                else if(armed && x <= level) {
                    armed = false;
                    return true;
                }
            }
            return false;
        }
    };

    static Schmitt makeSchmitt(int level, int hysteresis);
    bool timeMatches(SampleIndex duration) const;
    int couple(SampleIndex n, int x);
    void emit(SampleIndex detectIndex, SampleIndex eventIndex, bool rising);
    void step(SampleIndex n, int x);

    TriggerConfig config_;
    std::size_t lanes_ = 8;
    int latencyBeats_ = 3;
    SampleIndex couplingDelay_ = 0;

    EdgeDetector rise_;
    EdgeDetector fall_;
    Schmitt level_;
    Schmitt lower_;
    Schmitt upper_;

    /* Qualifier state */
    SampleIndex lastRise_ = 0;
    SampleIndex lastFall_ = 0;
    bool haveRise_ = false;
    bool haveFall_ = false;
    bool posActive_ = false;
    bool posReached_ = false;
    SampleIndex posStart_ = 0;
    bool negActive_ = false;
    bool negReached_ = false;
    SampleIndex negStart_ = 0;
    bool inside_ = false;
    bool windowPrimed_ = false;
    SampleIndex since_ = 0;
    bool stayFired_ = false;
    bool timeoutPrimed_ = false;
    SampleIndex lastEdge_ = 0;
    bool haveEdge_ = false;

    /* Coupling filters */
    int history_[kHfRejectTaps] = {};
    int historySum_ = 0;
    int historyPos_ = 0;
    bool historyPrimed_ = false;
    std::int32_t dcQ8_ = 0;
    std::int32_t beatSum_ = 0;
    std::int32_t beatCount_ = 0;
    bool dcPrimed_ = false;

    TriggerEvent queue_[kTriggerQueueCapacity];
    std::size_t head_ = 0;
    std::size_t count_ = 0;
    std::uint64_t detected_ = 0;
    std::uint64_t dropped_ = 0;
};

} // namespace freescope::dsp
