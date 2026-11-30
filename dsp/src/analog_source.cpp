#include "analog_source.hpp"

#include "fsdsp_rng.hpp"

#include <algorithm>
#include <cmath>

namespace freescope::dsp {
namespace {

/* Linear 0-100 % ramp of the given total width, centred on x = 0. */
double ramp(double x, double width)
{
    if(width <= 0.0) {
        return x >= 0.0 ? 1.0 : 0.0;
    }
    return clampValue(x / width + 0.5, 0.0, 1.0);
}

double fractionOf(double x) { return x - std::floor(x); }

/* A linear edge's 10-90 % time is 0.8 of its 0-100 % time. */
constexpr double kRampPer1090 = 1.0 / 0.8;

} // namespace

void AnalogSource::configure(const SourceConfig& config)
{
    config_ = config;
    config_.eventCount = std::min(config_.eventCount, kMaxSignalEvents);
    const double f = config_.frequencyHz > 0.0 ? config_.frequencyHz : 0.0;
    riseCycles_ = config_.riseSeconds * kRampPer1090 * f;
    fallCycles_ = config_.fallSeconds * kRampPer1090 * f;
    jitterCycles_ = config_.edgeJitterRmsSeconds * f;
    duty_ = config_.shape == Shape::Square ? 0.5 : clampValue(config_.dutyCycle, 0.0, 1.0);
    jitterKey_ = splitMix64(config_.seed ^ 0x6A09E667F3BCC909ull);
}

bool AnalogSource::addEvent(const SignalEvent& event)
{
    if(config_.eventCount >= kMaxSignalEvents) {
        return false;
    }
    config_.events[config_.eventCount++] = event;
    return true;
}

double AnalogSource::meanVolts() const
{
    switch(config_.shape) {
        case Shape::Square:
        case Shape::Pulse:
            return lowVolts() + config_.amplitudeVpp * duty_;
        default:
            return config_.offsetVolts;
    }
}

double AnalogSource::phaseCycles(double t) const
{
    const double f = config_.frequencyHz;
    const double rate = config_.modulationHz;
    switch(config_.modulation) {
        case Modulation::Fm:
            if(rate > 0.0) {
                return f * t + config_.modulationDepth / (kTwoPi * rate) * std::sin(kTwoPi * rate * t) +
                    config_.phaseCycles;
            }
            break;
        case Modulation::Chirp:
            if(rate > 0.0) {
                const double duration = 1.0 / rate;
                const double tau = t - std::floor(t / duration) * duration;
                return f * tau + (config_.modulationDepth - f) * tau * tau / (2.0 * duration) + config_.phaseCycles;
            }
            break;
        default:
            break;
    }
    return f * t + config_.phaseCycles;
}

double AnalogSource::edgeLevel(double cycles) const
{
    if(duty_ <= 0.0 || duty_ >= 1.0) return duty_;
    const double base = std::floor(cycles);
    double level = 0.0;
    for(int step = -1; step <= 1; ++step) {
        const double k = base + static_cast<double>(step);
        double rise = k;
        double fall = k + duty_;
        if(jitterCycles_ > 0.0) {
            const auto cycle = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::fmod(k, 0x1p62)));
            rise += jitterCycles_ * gaussianFromKey(jitterKey_ + 2u * cycle);
            fall += jitterCycles_ * gaussianFromKey(jitterKey_ + 2u * cycle + 1u);
        }
        level = std::max(level, std::min(ramp(cycles - rise, riseCycles_), ramp(fall - cycles, fallCycles_)));
    }
    return level;
}

double AnalogSource::eventsAt(double t) const
{
    double sum = 0.0;
    for(std::size_t i = 0; i < config_.eventCount; ++i) {
        const SignalEvent& event = config_.events[i];
        const double edge = event.edgeSeconds * kRampPer1090;
        double tau = t - event.startSeconds;
        if(event.repeatSeconds > 0.0) {
            if(tau < -edge) {
                continue;
            }
            tau -= std::floor(tau / event.repeatSeconds) * event.repeatSeconds;
            if(tau > event.widthSeconds + edge) {
                tau -= event.repeatSeconds;
            }
        }
        if(tau < -edge || tau > event.widthSeconds + edge) {
            continue;
        }
        sum += event.amplitudeVolts * std::min(ramp(tau, edge), ramp(event.widthSeconds - tau, edge));
    }
    return sum;
}

double AnalogSource::voltage(double t) const
{
    double value = config_.offsetVolts;
    if(config_.shape != Shape::Dc && config_.frequencyHz > 0.0) {
        const double cycles = phaseCycles(t);
        double s = 0.0;
        switch(config_.shape) {
            case Shape::Sine: s = std::sin(kTwoPi * cycles); break;
            case Shape::Square:
            case Shape::Pulse: s = 2.0 * edgeLevel(cycles) - 1.0; break;
            case Shape::Triangle: {
                const double u = fractionOf(cycles);
                s = u < 0.5 ? -1.0 + 4.0 * u : 3.0 - 4.0 * u;
                break;
            }
            case Shape::Sawtooth: s = -1.0 + 2.0 * fractionOf(cycles); break;
            case Shape::Dc: break;
        }
        if(config_.modulation == Modulation::Am) {
            s *= 1.0 + config_.modulationDepth * std::sin(kTwoPi * config_.modulationHz * t);
        }
        value += 0.5 * config_.amplitudeVpp * s;
    }
    return value + eventsAt(t);
}

} // namespace freescope::dsp
