#include "scope_model_internal.hpp"

#include <cmath>
#include <limits>

namespace freescope {

using namespace scope_model_internal;

namespace {

constexpr double kSimulationDriftRate = 0.37e-6;
constexpr double kSimulationCommonPeriod = 4e-6;

double waveSample(Waveform waveform, double cycles)
{
    switch(waveform) {
        case Waveform::Sine: return std::sin(kTau * cycles);
        case Waveform::Square: return cycles < 0.5 ? 1.0 : -1.0;
        case Waveform::Triangle: return (2.0 / kPi) * std::asin(std::sin(kTau * cycles));
        case Waveform::Pulse: return cycles < kSimulationPulseDuty ? 1.0 : kSimulationPulseLow;
    }
    return 0.0;
}

double unitCycle(double cycles)
{
    return cycles - std::floor(cycles);
}

} // namespace

double ScopeModel::screenTime(double fraction) const
{
    return ((fraction * kHorizontalDivisions - kHorizontalDivisions / 2) +
            horizontalPositionDivisions()) * secondsPerDivision() + triggerDelaySeconds() + busPanSeconds_;
}

double ScopeModel::screenTimeForChannel(std::size_t ch, double fraction) const
{
    return ((fraction * kHorizontalDivisions - kHorizontalDivisions / 2) +
            horizontalPositionDivisions()) * channelSecondsPerDivision(ch) + triggerDelaySeconds() + busPanSeconds_;
}

double ScopeModel::mathReferenceFrequencyHz(std::size_t srcCh) const
{
    if(srcCh >= kChannelCount) {
        return 1.0 / std::max(5.0 * secondsPerDivision(), 1e-12);
    }
    if(externalCaptureActive_ && srcCh < externalCapture_.channelCount) {
        const double fExt = externalCapture_.channels[srcCh].measurements.frequencyHz;
        if(std::isfinite(fExt) && fExt > 1.0) {
            return fExt;
        }
        const auto m = measurements(srcCh);
        if(std::isfinite(m.frequencyHz) && m.frequencyHz > 1.0) {
            return m.frequencyHz;
        }
        return 1.0 / std::max(5.0 * channelSecondsPerDivision(srcCh), 1e-12);
    }
    const double fSim = channels()[srcCh].frequencyHz;
    if(std::isfinite(fSim) && fSim > 1.0) {
        return fSim;
    }
    return 1.0 / std::max(5.0 * channelSecondsPerDivision(srcCh), 1e-12);
}

double ScopeModel::sampleVoltage(std::size_t ch, double t) const
{
    if(ch >= kTraceCount || !std::isfinite(t)) {
        return 0.0;
    }
    if(ch == kChannelCount) {
        if(!mathEnabled() || mathOperation() == MathOperation::Fft) {
            return 0.0;
        }
        const double first = sampleAnalogVoltage(mathSourceA(), t);
        const double second = sampleAnalogVoltage(mathSourceB(), t);
        switch(mathOperation()) {
            case MathOperation::Add: return std::clamp(first + second, -1e6, 1e6);
            case MathOperation::Subtract: return std::clamp(first - second, -1e6, 1e6);
            case MathOperation::Multiply: return std::clamp(first * second, -1e6, 1e6);
            case MathOperation::Invert: return std::clamp(-first, -1e6, 1e6);
            case MathOperation::Divide: {
                const double denom = std::fabs(second) < 1e-6 ? (second < 0.0 ? -1e-6 : 1e-6) : second;
                return std::clamp(first / denom, -1e4, 1e4);
            }
            case MathOperation::Abs: return std::fabs(first);
            case MathOperation::Sqrt: return std::sqrt(std::max(0.0, first));
            case MathOperation::Differentiate: {
                const std::size_t srcA = mathSourceA();
                double dt = 1e-9;
                if(externalCaptureActive_ && srcA < externalCapture_.channelCount &&
                   externalCapture_.channels[srcA].sampleRateHz > 0.0) {
                    dt = std::max(1e-12, 1.0 / externalCapture_.channels[srcA].sampleRateHz);
                }
                else {
                    const double fA = std::max(1.0, channels()[srcA].frequencyHz);
                    dt = std::clamp(0.005 / fA, 1e-10, 1e-4);
                }
                const double vPlus = sampleAnalogVoltage(srcA, t + dt);
                const double vMinus = sampleAnalogVoltage(srcA, t - dt);
                return std::clamp((vPlus - vMinus) / (2.0 * dt), -1e12, 1e12);
            }
            case MathOperation::Integrate: {
                const std::size_t srcA = mathSourceA();
                if(!externalCaptureActive_ && !(settings_.bus.enabled && settings_.bus.demo) &&
                   srcA < kChannelCount) {
                    const auto& trace = currentTrace();
                    if(trace.coupling[srcA] == Coupling::GND) {
                        return 0.0;
                    }
                    const auto& channel = channels()[srcA];
                    const double probe = probeRatioScale(channel.probeRatioIndex);
                    const double freq = std::max(1e-6, channel.frequencyHz);
                    const double period = 1.0 / freq;
                    const double halfVpp = channel.peakToPeakVolts * 0.5 * probe;
                    const double u = unitCycle((t + trace.time - trace.skew[srcA]) * freq +
                                               channel.phaseRadians / kTau);
                    switch(channel.waveform) {
                        case Waveform::Sine:
                            return -(halfVpp * period / kTau) * std::cos(kTau * u);
                        case Waveform::Square:
                            return halfVpp * period * (u < 0.5 ? (u - 0.25) : (0.75 - u));
                        case Waveform::Triangle:
                            if(u < 0.25) return halfVpp * period * (2.0 * u * u - 0.125);
                            if(u < 0.75) return halfVpp * period * (-2.0 * (u - 0.5) * (u - 0.5) + 0.125);
                            return halfVpp * period * (2.0 * (u - 1.0) * (u - 1.0) - 0.125);
                        case Waveform::Pulse: {
                            const double d = kSimulationPulseDuty;
                            const double peak = halfVpp * (1.0 - kSimulationPulseLow) * d * (1.0 - d) * period;
                            return u < d ? peak * (u / d - 0.5) : peak * ((1.0 - u) / (1.0 - d) - 0.5);
                        }
                    }
                    return 0.0;
                }
                constexpr std::size_t kIntPoints = 512;
                struct IntegrateCache {
                    const ScopeModel* owner = nullptr;
                    std::size_t source = 0;
                    std::uint64_t waveRev = 0;
                    std::uint64_t modelRev = 0;
                    double t0 = 0.0;
                    double span = 0.0;
                    double raw[kIntPoints]{};
                    double values[kIntPoints]{};
                    bool valid = false;
                };
                static IntegrateCache cache{};
                const double t0 = screenTimeForChannel(srcA, 0.0);
                const double span = screenTimeForChannel(srcA, 1.0) - t0;
                if(!(span > 0.0)) return 0.0;
                if(!cache.valid || cache.owner != this || cache.source != srcA ||
                   cache.waveRev != waveformRevision_ || cache.modelRev != revision_ ||
                   cache.t0 != t0 || cache.span != span) {
                    const double dt = span / static_cast<double>(kIntPoints - 1U);
                    double mean = 0.0;
                    for(std::size_t i = 0; i < kIntPoints; ++i) {
                        cache.raw[i] = sampleAnalogVoltage(srcA, t0 + static_cast<double>(i) * dt);
                        mean += cache.raw[i];
                    }
                    mean /= static_cast<double>(kIntPoints);
                    cache.values[0] = 0.0;
                    double acc = 0.0;
                    for(std::size_t i = 1; i < kIntPoints; ++i) {
                        acc += 0.5 * ((cache.raw[i - 1U] - mean) + (cache.raw[i] - mean)) * dt;
                        cache.values[i] = acc;
                    }
                    cache.owner = this;
                    cache.source = srcA;
                    cache.waveRev = waveformRevision_;
                    cache.modelRev = revision_;
                    cache.t0 = t0;
                    cache.span = span;
                    cache.valid = true;
                }
                const double frac = std::clamp((t - t0) / span, 0.0, 1.0);
                const double pos = frac * static_cast<double>(kIntPoints - 1U);
                const std::size_t i0 = static_cast<std::size_t>(pos);
                const std::size_t i1 = std::min(i0 + 1U, kIntPoints - 1U);
                const double f = pos - static_cast<double>(i0);
                return cache.values[i0] + (cache.values[i1] - cache.values[i0]) * f;
            }
            case MathOperation::Fft: return 0.0;
        }
        return 0.0;
    }
    double voltage = sampleAnalogVoltage(ch, t);
    if(acquisitionMode() == AcquisitionMode::PeakDetect && channels()[ch].waveform == Waveform::Pulse) {
        const double sampleInterval = channelSecondsPerDivision(ch) / kSimulationSamplesPerDivision;
        const double halfInterval = sampleInterval * 0.5;
        for(int sample = -2; sample <= 2; ++sample) {
            const double candidate = sampleAnalogVoltage(ch, t + static_cast<double>(sample) * halfInterval);
            if(std::abs(candidate) > std::abs(voltage)) {
                voltage = candidate;
            }
        }
    }
    return voltage;
}

double ScopeModel::sampleAnalogVoltage(std::size_t ch, double t) const
{
    if(ch >= kChannelCount || !std::isfinite(t)) {
        return 0.0;
    }
    const auto& channel = channels()[ch];
    constexpr std::array<double, 4> kProbeScales{1.0, 10.0, 100.0, 1000.0};
    const double probe = kProbeScales[static_cast<std::size_t>(std::clamp(channel.probeRatioIndex, 0, 3))];
    if(settings_.bus.enabled && settings_.bus.demo) {
        const auto demo = busDemoCapture();
        const auto& line = demo.channels[ch];
        const double sample = std::floor((demo.triggerTimeSeconds + t) * line.sampleRateHz);
        if(sample < 0.0 || sample >= static_cast<double>(line.sampleCount)) return 0.0;
        return static_cast<double>(line.samples[static_cast<std::size_t>(sample)]) / 16384.0;
    }
    if(externalCaptureActive_ && ch < externalCapture_.channelCount) {
        if(channel.coupling == Coupling::GND) {
            return 0.0;
        }
        const auto& capture = externalCapture_.channels[ch];
        double position = (externalCapture_.triggerTimeSeconds + t) * capture.sampleRateHz -
                          static_cast<double>(capture.firstSample);
        if(!std::isfinite(position) || capture.sampleCount == 0U) {
            return 0.0;
        }
        const bool rollCyclic = (channelSecondsPerDivision(ch) >= 100e-3);
        if(rollCyclic) {
            const double countD = static_cast<double>(capture.sampleCount);
            position = std::fmod(position, countD);
            if(position < 0.0) position += countD;
        } else {
            const double maxPos = static_cast<double>(capture.sampleCount - 1);
            if(position < -1e-6 || position > maxPos + 1e-6) {
                return 0.0;
            }
            position = std::clamp(position, 0.0, maxPos);
        }
        const auto firstRaw = static_cast<std::size_t>(position) % capture.sampleCount;
        const std::size_t rollOff = rollCyclic ? (externalCapture_.rollSampleOffset % capture.sampleCount) : 0U;
        auto rolledSample = [&](std::size_t idx) -> std::int16_t {
            return capture.samples[(idx + rollOff) % capture.sampleCount];
        };
        const double fraction = position - std::floor(position);
        double code = 0.0;
        /* Fast timebases (<= 50 ns/div): 8-tap Lanczos-4 sinc(x) reconstruction eliminates
           piecewise-linear corner distortion when few ADC samples span the screen. */
        if(channelSecondsPerDivision(ch) <= 50e-9 && fraction > 1e-6 && fraction < 1.0 - 1e-6 &&
           capture.sampleCount >= 8U) {
            constexpr double kPiVal = 3.14159265358979323846;
            auto sincFn = [&](double x) {
                return std::fabs(x) < 1e-9 ? 1.0 : std::sin(kPiVal * x) / (kPiVal * x);
            };
            double sum = 0.0;
            double wsum = 0.0;
            const std::int64_t lastIdx = static_cast<std::int64_t>(capture.sampleCount - 1U);
            const std::int64_t baseIdx = static_cast<std::int64_t>(firstRaw);
            for(int k = -3; k <= 4; ++k) {
                const double d = fraction - static_cast<double>(k);
                const double w = sincFn(d) * sincFn(d * 0.25);
                const std::size_t idx = static_cast<std::size_t>(
                    std::clamp<std::int64_t>(baseIdx + k, 0, lastIdx));
                sum += w * static_cast<double>(rolledSample(idx));
                wsum += w;
            }
            code = wsum > 0.0 ? (sum / wsum) : static_cast<double>(rolledSample(firstRaw));
        } else {
            const double firstCode = rolledSample(firstRaw);
            const double nextCode = firstRaw + 1 < capture.sampleCount ? rolledSample(firstRaw + 1) : firstCode;
            code = firstCode + (nextCode - firstCode) * fraction;
        }
        const double rawVolts = code * (capture.voltsPerCode / 256.0) + capture.offsetVolts;
        const double acShift = (channel.coupling == Coupling::AC && !externalCapture_.preProcessedAc)
                                   ? externalCaptureMeanVolts_[ch]
                                   : 0.0;
        return (rawVolts - acShift) * probe;
    }
    const auto& trace = currentTrace();
    const auto coupling = trace.coupling[ch];
    if(coupling == Coupling::GND) {
        return 0.0;
    }
    const double cycles = unitCycle((t + trace.time - trace.skew[ch]) * channel.frequencyHz +
                                    channel.phaseRadians / kTau);
    const double dc = coupling == Coupling::AC ? waveMean(channel.waveform) : 0.0;
    const double signal = (waveSample(channel.waveform, cycles) - dc) * channel.peakToPeakVolts * 0.5;
    double noise = channel.peakToPeakVolts * 0.005 *
        (std::sin(kTau * 1.37e6 * (t + trace.time) + static_cast<double>(ch)) +
         0.5 * std::sin(kTau * 2.91e6 * (t + trace.time) + static_cast<double>(ch) * 0.37));
    if(acquisitionMode() == AcquisitionMode::HighRes) {
        noise *= 0.25;
    }
    else if(acquisitionMode() == AcquisitionMode::Average) {
        noise /= std::sqrt(static_cast<double>(averageCount()));
    }
    return (signal + noise) * probe;
}

bool ScopeModel::sampleExternalVoltageRange(std::size_t ch, double t0, double t1,
                                            double& outMinVolts, double& outMaxVolts) const
{
    if(!externalCaptureActive_ || ch >= kChannelCount || ch >= externalCapture_.channelCount) {
        return false;
    }
    if((settings_.bus.enabled && settings_.bus.demo) || !std::isfinite(t0) || !std::isfinite(t1)) {
        return false;
    }
    const auto& channel = channels()[ch];
    if(channel.coupling == Coupling::GND) {
        outMinVolts = 0.0;
        outMaxVolts = 0.0;
        return true;
    }
    const auto& capture = externalCapture_.channels[ch];
    if(capture.samples == nullptr || capture.sampleCount == 0U ||
       !(capture.sampleRateHz > 0.0) || !std::isfinite(capture.sampleRateHz)) {
        return false;
    }
    double p0 = (externalCapture_.triggerTimeSeconds + t0) * capture.sampleRateHz -
                static_cast<double>(capture.firstSample);
    double p1 = (externalCapture_.triggerTimeSeconds + t1) * capture.sampleRateHz -
                static_cast<double>(capture.firstSample);
    if(!std::isfinite(p0) || !std::isfinite(p1)) {
        return false;
    }
    if(p1 < p0) {
        std::swap(p0, p1);
    }

    constexpr std::array<double, 4> kProbeScales{1.0, 10.0, 100.0, 1000.0};
    const double probe = kProbeScales[static_cast<std::size_t>(std::clamp(channel.probeRatioIndex, 0, 3))];
    const double voltsPerQ88 = capture.voltsPerCode / 256.0;
    const double acShift = (channel.coupling == Coupling::AC && !externalCapture_.preProcessedAc)
                               ? externalCaptureMeanVolts_[ch]
                               : 0.0;
    const auto codeToVolts = [&](double code) -> double {
        return (code * voltsPerQ88 + capture.offsetVolts - acShift) * probe;
    };

    const bool rollCyclic = (channelSecondsPerDivision(ch) >= 100e-3);
    const std::size_t count = capture.sampleCount;
    const std::size_t rollOff = rollCyclic ? (externalCapture_.rollSampleOffset % count) : 0U;
    const auto sampleAt = [&](std::int64_t idx) -> std::int16_t {
        if(rollCyclic) {
            const std::int64_t countI = static_cast<std::int64_t>(count);
            std::int64_t m = idx % countI;
            if(m < 0) m += countI;
            return capture.samples[(static_cast<std::size_t>(m) + rollOff) % count];
        }
        const std::int64_t clamped = std::clamp<std::int64_t>(idx, 0, static_cast<std::int64_t>(count - 1U));
        return capture.samples[static_cast<std::size_t>(clamped)];
    };

    const double maxPos = static_cast<double>(count - 1U);
    if(!rollCyclic && (p1 < -1e-6 || p0 > maxPos + 1e-6)) {
        outMinVolts = 0.0;
        outMaxVolts = 0.0;
        return true;
    }

    const AcquisitionMode mode = acquisitionMode();
    if(p1 - p0 <= 1.5) {
        if(mode == AcquisitionMode::HighRes && count >= 9U) {
            constexpr double kGauss[9] = {1.0, 8.0, 28.0, 56.0, 70.0, 56.0, 28.0, 8.0, 1.0};
            const std::int64_t center = static_cast<std::int64_t>(std::llround(0.5 * (p0 + p1)));
            double sum = 0.0;
            for(int k = -4; k <= 4; ++k) {
                sum += kGauss[k + 4] * static_cast<double>(sampleAt(center + k));
            }
            const double v = codeToVolts(sum / 256.0);
            outMinVolts = v;
            outMaxVolts = v;
            return true;
        }
        return false;
    }

    std::int64_t i0 = static_cast<std::int64_t>(std::floor(p0));
    std::int64_t i1 = static_cast<std::int64_t>(std::ceil(p1));
    if(!rollCyclic) {
        i0 = std::clamp<std::int64_t>(i0, 0, static_cast<std::int64_t>(count - 1U));
        i1 = std::clamp<std::int64_t>(i1, 0, static_cast<std::int64_t>(count - 1U));
    }
    if(i1 < i0) std::swap(i0, i1);
    const std::int64_t span = i1 - i0 + 1;

    if(mode == AcquisitionMode::HighRes) {
        if(span < 9 && count >= 9U) {
            constexpr double kGauss[9] = {1.0, 8.0, 28.0, 56.0, 70.0, 56.0, 28.0, 8.0, 1.0};
            const std::int64_t center = (i0 + i1) / 2;
            double sum = 0.0;
            for(int k = -4; k <= 4; ++k) {
                sum += kGauss[k + 4] * static_cast<double>(sampleAt(center + k));
            }
            const double v = codeToVolts(sum / 256.0);
            outMinVolts = v;
            outMaxVolts = v;
            return true;
        }
        const std::int64_t step = std::max<std::int64_t>(1, span / 256);
        double sum = 0.0;
        std::int64_t nAcc = 0;
        for(std::int64_t i = i0; i <= i1; i += step) {
            sum += static_cast<double>(sampleAt(i));
            ++nAcc;
        }
        const double v = codeToVolts(nAcc > 0 ? (sum / static_cast<double>(nAcc)) : 0.0);
        outMinVolts = v;
        outMaxVolts = v;
        return true;
    }

    const std::int64_t budget = (mode == AcquisitionMode::PeakDetect || mode == AcquisitionMode::Envelope) ? 2048 : 256;
    const std::int64_t step = std::max<std::int64_t>(1, span / budget);
    std::int16_t minCode = sampleAt(i0);
    std::int16_t maxCode = minCode;
    const auto updateAt = [&](std::int64_t idx) {
        const std::int16_t s = sampleAt(idx);
        if(s < minCode) minCode = s;
        if(s > maxCode) maxCode = s;
        if(capture.maximumSamples != nullptr && !rollCyclic) {
            const std::size_t cIdx = static_cast<std::size_t>(
                std::clamp<std::int64_t>(idx, 0, static_cast<std::int64_t>(count - 1U)));
            const std::int16_t hi = capture.maximumSamples[cIdx];
            if(hi < minCode) minCode = hi;
            if(hi > maxCode) maxCode = hi;
        }
    };
    for(std::int64_t i = i0; i <= i1; i += step) {
        updateAt(i);
    }
    if((i1 - i0) % step != 0) {
        updateAt(i1);
    }
    outMinVolts = codeToVolts(static_cast<double>(minCode));
    outMaxVolts = codeToVolts(static_cast<double>(maxCode));
    if(outMinVolts > outMaxVolts) {
        std::swap(outMinVolts, outMaxVolts);
    }
    return true;
}

std::optional<double> ScopeModel::triggerTime() const
{
    const auto& source = channels()[triggerSource()];
    if(source.coupling == Coupling::GND) {
        return std::nullopt;
    }
    if(settings_.triggerNoiseReject && source.peakToPeakVolts < 0.02) {
        return std::nullopt;
    }
    if(settings_.triggerType == TriggerType::PulseWidth) {
        if(source.waveform != Waveform::Pulse && source.waveform != Waveform::Square) {
            return std::nullopt;
        }
        const double duty = source.waveform == Waveform::Pulse ? kSimulationPulseDuty : 0.5;
        const double measuredWidth = duty / source.frequencyHz;
        const double tolerance = std::max(1e-9, settings_.pulseWidthSeconds * 0.01);
        bool matched = false;
        switch(settings_.pulseCondition) {
            case PulseCondition::Less: matched = measuredWidth < settings_.pulseWidthSeconds; break;
            case PulseCondition::Greater: matched = measuredWidth > settings_.pulseWidthSeconds; break;
            case PulseCondition::Equal: matched = std::abs(measuredWidth - settings_.pulseWidthSeconds) <= tolerance; break;
        }
        if(!matched) {
            return std::nullopt;
        }
    }
    const double dc = source.coupling == Coupling::AC ? waveMean(source.waveform) : 0.0;
    const double probe = probeRatioScale(source.probeRatioIndex);
    const double halfVpp = source.peakToPeakVolts * probe * 0.5;
    if(settings_.triggerType == TriggerType::Runt) {
        /* Positive runt: crosses lower upward without reaching upper, confirmed on trailing lower crossing.
           Negative runt: crosses upper downward without reaching lower, confirmed on trailing upper crossing. */
        const double peakV = (1.0 - dc) * halfVpp;
        const double baseV = ((source.waveform == Waveform::Pulse ? kSimulationPulseLow : -1.0) - dc) * halfVpp;
        const double lo = static_cast<double>(settings_.triggerLowerLevel);
        const double hi = static_cast<double>(settings_.triggerUpperLevel);
        const bool posRunt = hi > lo && baseV < lo && peakV >= lo && peakV < hi;
        const bool negRunt = hi > lo && peakV > hi && baseV <= hi && baseV > lo;
        const bool allowPos = (settings_.triggerSlope == TriggerSlope::Rising || settings_.triggerSlope == TriggerSlope::Both);
        const bool allowNeg = (settings_.triggerSlope == TriggerSlope::Falling || settings_.triggerSlope == TriggerSlope::Both);
        if(allowPos && posRunt) {
            double crossing = 0.5;
            if(source.waveform == Waveform::Pulse) {
                crossing = kSimulationPulseDuty;
            } else if(source.waveform == Waveform::Sine) {
                const double normLo = std::clamp(lo / halfVpp + dc, -0.999999, 0.999999);
                crossing = 0.5 - std::asin(normLo) / kTau;
            } else if(source.waveform == Waveform::Triangle) {
                const double normLo = std::clamp(lo / halfVpp + dc, -0.999999, 0.999999);
                crossing = 0.5 - normLo / 4.0;
            }
            return (crossing - source.phaseRadians / kTau) / source.frequencyHz + source.skewSeconds;
        }
        if(allowNeg && negRunt) {
            double crossing = 1.0;
            if(source.waveform == Waveform::Sine) {
                const double normHi = std::clamp(hi / halfVpp + dc, -0.999999, 0.999999);
                crossing = 1.0 + std::asin(normHi) / kTau;
            } else if(source.waveform == Waveform::Triangle) {
                const double normHi = std::clamp(hi / halfVpp + dc, -0.999999, 0.999999);
                crossing = 1.0 + normHi / 4.0;
            }
            return (crossing - source.phaseRadians / kTau) / source.frequencyHz + source.skewSeconds;
        }
        return std::nullopt;
    }
    if(settings_.triggerType == TriggerType::Window) {
        /* Window (Enter condition matching dsp::TriggerEngine): fires only when signal actually enters [lo, hi].
           Discontinuous Square/Pulse waves jump directly between baseV and peakV, so the destination level
           must lie inside [lo, hi]; continuous Sine/Triangle waves traverse the interior smoothly. */
        const double peakV = (1.0 - dc) * halfVpp;
        const double baseV = ((source.waveform == Waveform::Pulse ? kSimulationPulseLow : -1.0) - dc) * halfVpp;
        const double lo = static_cast<double>(settings_.triggerLowerLevel);
        const double hi = static_cast<double>(settings_.triggerUpperLevel);
        const bool discontinuous = (source.waveform == Waveform::Square || source.waveform == Waveform::Pulse);
        const bool entersFromBelow = hi > lo && baseV < lo &&
            (discontinuous ? (peakV >= lo && peakV <= hi) : (peakV >= lo));
        const bool entersFromAbove = hi > lo && peakV > hi &&
            (discontinuous ? (baseV >= lo && baseV <= hi) : (baseV <= hi));
        const bool allowRise = (settings_.triggerSlope == TriggerSlope::Rising || settings_.triggerSlope == TriggerSlope::Both);
        const bool allowFall = (settings_.triggerSlope == TriggerSlope::Falling || settings_.triggerSlope == TriggerSlope::Both);
        const bool fireRise = allowRise && entersFromBelow;
        const bool fireFall = allowFall && entersFromAbove;
        if(!fireRise && !fireFall) {
            return std::nullopt;
        }
        double crossing = 0.0;
        if(fireRise) {
            const double normLo = std::clamp(lo / halfVpp + dc, -0.999999, 0.999999);
            if(source.waveform == Waveform::Sine) crossing = std::asin(normLo) / kTau;
            else if(source.waveform == Waveform::Triangle) crossing = normLo / 4.0;
            else crossing = 0.0;
        } else {
            const double normHi = std::clamp(hi / halfVpp + dc, -0.999999, 0.999999);
            if(source.waveform == Waveform::Sine) crossing = 0.5 - std::asin(normHi) / kTau;
            else if(source.waveform == Waveform::Triangle) crossing = 0.5 - normHi / 4.0;
            else crossing = source.waveform == Waveform::Pulse ? kSimulationPulseDuty : 0.5;
        }
        return (crossing - source.phaseRadians / kTau) / source.frequencyHz + source.skewSeconds;
    }
    if(settings_.triggerType == TriggerType::SlewRate) {
        /* SlewRate qualifies exact transition duration between lower and upper thresholds. */
        const double lo = static_cast<double>(settings_.triggerLowerLevel);
        const double hi = static_cast<double>(settings_.triggerUpperLevel);
        const double peakV = (1.0 - dc) * halfVpp;
        const double baseV = ((source.waveform == Waveform::Pulse ? kSimulationPulseLow : -1.0) - dc) * halfVpp;
        if(!(hi > lo && baseV < lo && peakV > hi)) {
            return std::nullopt;
        }
        const double normLo = std::clamp(lo / halfVpp + dc, -0.999999, 0.999999);
        const double normHi = std::clamp(hi / halfVpp + dc, -0.999999, 0.999999);
        double dtSpan = 0.0;
        double crossingRise = 0.0;
        double crossingFall = 0.5;
        if(source.waveform == Waveform::Sine) {
            const double cLo = std::asin(normLo) / kTau;
            const double cHi = std::asin(normHi) / kTau;
            dtSpan = (cHi - cLo) / source.frequencyHz;
            crossingRise = cHi;
            crossingFall = 0.5 - cLo;
        } else if(source.waveform == Waveform::Triangle) {
            const double cLo = normLo / 4.0;
            const double cHi = normHi / 4.0;
            dtSpan = (cHi - cLo) / source.frequencyHz;
            crossingRise = cHi;
            crossingFall = 0.5 - cLo;
        } else {
            dtSpan = 1e-9; // ideal step edge for Square/Pulse
            crossingRise = 0.0;
            crossingFall = source.waveform == Waveform::Pulse ? kSimulationPulseDuty : 0.5;
        }
        const double tol = std::max(1e-9, settings_.pulseWidthSeconds * 0.05);
        bool ok = false;
        switch(settings_.pulseCondition) {
            case PulseCondition::Less: ok = dtSpan < settings_.pulseWidthSeconds; break;
            case PulseCondition::Greater: ok = dtSpan > settings_.pulseWidthSeconds; break;
            case PulseCondition::Equal: ok = std::fabs(dtSpan - settings_.pulseWidthSeconds) <= tol; break;
        }
        if(!ok) return std::nullopt;
        const double crossing = triggerSlope() == TriggerSlope::Falling ? crossingFall : crossingRise;
        return (crossing - source.phaseRadians / kTau) / source.frequencyHz + source.skewSeconds;
    }
    const double level = triggerLevelVolts() / (source.peakToPeakVolts * probe * 0.5) + dc;
    double crossing;
    switch(source.waveform) {
        case Waveform::Sine:
        case Waveform::Triangle:
            if(level <= -1.0 || level >= 1.0) {
                return std::nullopt;
            }
            crossing = source.waveform == Waveform::Sine ? std::asin(level) / kTau : level / 4.0;
            if(triggerSlope() == TriggerSlope::Falling) {
                crossing = 0.5 - crossing;
            }
            break;
        case Waveform::Square:
        case Waveform::Pulse: {
            const bool pulse = source.waveform == Waveform::Pulse;
            if(level <= (pulse ? kSimulationPulseLow : -1.0) || level >= 1.0) {
                return std::nullopt;
            }
            crossing = triggerSlope() == TriggerSlope::Falling ? (pulse ? kSimulationPulseDuty : 0.5) : 0.0;
            break;
        }
        default:
            return std::nullopt;
    }
    return (crossing - source.phaseRadians / kTau) / source.frequencyHz + source.skewSeconds;
}

const ScopeModel::Trace& ScopeModel::currentTrace() const
{
    const auto first = traces_.front().index;
    const auto last = traces_.back().index;
    const auto frame = settings_.historyFrame.value_or(last);
    return traces_[static_cast<std::size_t>(std::clamp(frame, first, last) - first)];
}

void ScopeModel::capture(double time)
{
    Trace trace{nextTraceIndex_++, time, {}, {}};
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        trace.coupling[ch] = channels()[ch].coupling;
        trace.skew[ch] = channels()[ch].skewSeconds;
    }
    if(traces_.full()) {
        traces_.erase(std::size_t{0});
    }
    traces_.push_back(trace);
    settings_.historyFrame.reset();
    ++waveformRevision_;
    updateMeasurementStatistics();
}

void ScopeModel::resetAcquisition()
{
    traces_.clear();
    autoTime_ = 0.0;
    nextTraceIndex_ = 1;
    updateTriggerState();
    const auto crossing = triggerTime();
    capture(crossing.value_or(0.0));
    if(crossing && isRunning() && captureMode() != CaptureMode::Single) {
        triggerState_ = TriggerState::Triggered;
    }
}

void ScopeModel::updateTriggerState()
{
    triggerElapsed_ = settings_.triggerHoldoff;
    if(!isRunning()) {
        triggerState_ = TriggerState::Stop;
    }
    else if(captureMode() == CaptureMode::Auto && !triggerTime()) {
        triggerState_ = TriggerState::Auto;
    }
    else {
        triggerState_ = TriggerState::Ready;
    }
}

void ScopeModel::advance(double elapsedSeconds)
{
    if(!std::isfinite(elapsedSeconds) || elapsedSeconds <= 0.0) {
        return;
    }
    tickBus();
    elapsedSeconds_ += elapsedSeconds;
    if(toastState_.visible) {
        toastState_.remainingSeconds = std::max(0.0, toastState_.remainingSeconds - elapsedSeconds);
        if(toastState_.remainingSeconds == 0.0) {
            toastState_.visible = false;
            toastState_.text.clear();
            markRevisionChanged();
        }
    }
    if(externalCaptureActive_) return;
    if(!isRunning()) return;
    const auto previousHistory = historyIndex();
    const auto previousState = triggerState_;
    const bool wasRunning = isRunning();
    autoTime_ = std::fmod(autoTime_ + kSimulationDriftRate * elapsedSeconds, kSimulationCommonPeriod);
    const auto crossing = triggerTime();
    if(crossing) {
        triggerElapsed_ += elapsedSeconds;
        if(triggerElapsed_ >= settings_.triggerHoldoff) {
            capture(*crossing);
            triggerElapsed_ = 0.0;
            if(captureMode() == CaptureMode::Single) {
                addNotification(NotificationSeverity::Info, "Single trigger captured");
                settings_.running = false;
                triggerState_ = TriggerState::Stop;
            }
            else {
                triggerState_ = TriggerState::Triggered;
            }
        }
    }
    else if(captureMode() == CaptureMode::Auto) {
        capture(autoTime_);
        triggerState_ = TriggerState::Auto;
    }
    else {
        triggerState_ = TriggerState::Ready;
    }
    if(previousHistory != historyIndex() || previousState != triggerState_ || wasRunning != isRunning()) {
        markRevisionChanged();
    }
}

void ScopeModel::forceTrigger()
{
    capture(autoTime_);
    triggerElapsed_ = 0.0;
    if(captureMode() == CaptureMode::Single) {
        addNotification(NotificationSeverity::Info, "Single trigger captured");
        settings_.running = false;
    }
    triggerState_ = isRunning() ? TriggerState::Triggered : TriggerState::Stop;
}

void ScopeModel::setExternalHistoryRange(std::uint64_t oldestIndex, std::uint64_t latestIndex,
                                         std::uint64_t currentIndex)
{
    externalHistoryOldest_ = oldestIndex;
    externalHistoryLatest_ = latestIndex;
    externalHistoryCurrent_ = currentIndex;
    ++statusHeaderRevision_;
}

void ScopeModel::stepHistoryPublic(int steps)
{
    changeHistory(steps);
    markRevisionChanged();
}

void ScopeModel::changeHistory(int steps)
{
    if(externalCaptureActive_ && externalHistoryHook_ != nullptr &&
       externalHistoryLatest_ >= externalHistoryOldest_ && externalHistoryLatest_ > 0U) {
        const auto countU = externalHistoryLatest_ - externalHistoryOldest_ + 1U;
        const int count = static_cast<int>(std::min<std::uint64_t>(countU, 1000000U));
        const int displayed = static_cast<int>(
            std::min<std::uint64_t>(externalHistoryCurrent_ >= externalHistoryOldest_
                                        ? (externalHistoryCurrent_ - externalHistoryOldest_)
                                        : 0U,
                                    static_cast<std::uint64_t>(std::max(0, count - 1))));
        const int next = boundedStep(displayed, steps, count);
        if(next == displayed) {
            return;
        }
        const std::uint64_t targetIdx = externalHistoryOldest_ + static_cast<std::uint64_t>(next);
        if(externalHistoryHook_(targetIdx, externalHistoryCtx_)) {
            externalHistoryCurrent_ = targetIdx;
            settings_.running = false;
            triggerState_ = TriggerState::Stop;
            ++statusHeaderRevision_;
        }
        return;
    }
    const auto first = traces_.front().index;
    const int displayed = static_cast<int>(historyIndex() - first);
    const int next = boundedStep(displayed, steps, static_cast<int>(traces_.size()));
    if(next == displayed) {
        return;
    }
    settings_.historyFrame = first + static_cast<std::uint64_t>(next);
    settings_.running = false;
    triggerState_ = TriggerState::Stop;
}

void ScopeModel::setCaptureMode(CaptureMode mode)
{
    settings_.captureMode = mode;
    settings_.running = true;
    updateTriggerState();
    if(mode == CaptureMode::Single) addNotification(NotificationSeverity::Info, "Single trigger armed");
}

void ScopeModel::toggleRunning()
{
    settings_.running = !isRunning();
    if(settings_.running && settings_.captureMode == CaptureMode::Single) {
        settings_.captureMode = CaptureMode::Auto;
    }
    updateTriggerState();
}

namespace {

static_assert(sizeof(ScopeModel) < 64U * 1024U, "ScopeModel must remain under 64 KiB");

struct ComputedWaveformMetrics {
    double frequencyHz = 0.0;
    double periodSeconds = 0.0;
    double peakToPeakVolts = 0.0;
    double maxVolts = 0.0;
    double minVolts = 0.0;
    double vTopVolts = 0.0;
    double vBaseVolts = 0.0;
    bool bimodal = false;
    bool valid = false;
    double amplitudeVolts = 0.0;
    double rmsVolts = 0.0;
    double meanVolts = 0.0;
    double rawRmsVolts = 0.0;
    double rawMeanVolts = 0.0;
    double riseTimeSeconds = std::numeric_limits<double>::quiet_NaN();
    double fallTimeSeconds = std::numeric_limits<double>::quiet_NaN();
    double dutyCycle = std::numeric_limits<double>::quiet_NaN();
    double pulseWidthSeconds = std::numeric_limits<double>::quiet_NaN();
};

double crossingFrac(double a, double b, double level, double rightIdx, bool rising)
{
    const bool crossed = rising ? (a < level && b >= level) : (a > level && b <= level);
    if(!crossed) {
        return -1.0;
    }
    const double denom = b - a;
    return std::abs(denom) > 1e-18 ? (rightIdx - (b - level) / denom) : rightIdx;
}

template<typename SampleFn, typename MaxSampleFn>
ComputedWaveformMetrics analyzeSampledSeriesEx(std::size_t count, double dt, SampleFn sampleAt,
                                               bool hasEnvelope, MaxSampleFn maxSampleAt)
{
    ComputedWaveformMetrics m;
    if(count < 2 || !std::isfinite(dt) || dt <= 0.0) {
        return m;
    }
    double repMin = std::numeric_limits<double>::infinity();
    double repMax = -std::numeric_limits<double>::infinity();
    double envMin = std::numeric_limits<double>::infinity();
    double envMax = -std::numeric_limits<double>::infinity();
    const double v0 = sampleAt(0);
    if(!std::isfinite(v0)) {
        return m;
    }
    double sumD = 0.0;
    double sumD2 = 0.0;
    for(std::size_t i = 0; i < count; ++i) {
        const double v = sampleAt(i);
        if(!std::isfinite(v)) {
            return m;
        }
        if(v < repMin) repMin = v;
        if(v > repMax) repMax = v;
        if(v < envMin) envMin = v;
        if(v > envMax) envMax = v;
        if(hasEnvelope) {
            const double vmax = maxSampleAt(i);
            if(!std::isfinite(vmax)) {
                return m;
            }
            if(vmax < envMin) envMin = vmax;
            if(vmax > envMax) envMax = vmax;
        }
        const double d = v - v0;
        sumD += d;
        sumD2 += d * d;
    }
    const double invN = 1.0 / static_cast<double>(count);
    const double meanD = sumD * invN;
    const double rawMean = v0 + meanD;
    const double rawVar = std::max(0.0, sumD2 * invN - meanD * meanD);
    const double rawRms = std::sqrt(std::max(0.0, rawMean * rawMean + rawVar));
    if(!std::isfinite(rawMean) || !std::isfinite(rawRms) || !std::isfinite(envMax - envMin)) {
        return m;
    }

    m.minVolts = envMin;
    m.maxVolts = envMax;
    m.peakToPeakVolts = envMax - envMin;
    m.rawMeanVolts = rawMean;
    m.rawRmsVolts = rawRms;
    m.meanVolts = rawMean;
    m.rmsVolts = rawRms;
    m.vTopVolts = repMax;
    m.vBaseVolts = repMin;
    m.amplitudeVolts = repMax - repMin;
    m.valid = true;

    const double repSpan = repMax - repMin;
    if(repSpan <= 1e-6) {
        return m;
    }

    /* IEEE 181 128-bin histogram mode estimator (matches dsp/src/measurements.cpp::stateLevels). */
    if(count >= 16) {
        constexpr std::size_t kBins = 128;
        std::array<std::size_t, kBins> counts{};
        std::array<double, kBins> sums{};
        const double binScale = static_cast<double>(kBins - 1) / repSpan;
        for(std::size_t i = 0; i < count; ++i) {
            const double v = sampleAt(i);
            const auto bin = std::min<std::size_t>(
                kBins - 1, static_cast<std::size_t>(std::max(0.0, (v - repMin) * binScale + 0.5)));
            ++counts[bin];
            sums[bin] += v;
        }
        std::array<std::size_t, kBins> density{};
        for(std::size_t i = 0; i < kBins; ++i) {
            density[i] = counts[i] + (i > 0 ? counts[i - 1] : 0) + (i + 1 < kBins ? counts[i + 1] : 0);
        }
        const auto lead = static_cast<std::size_t>(std::max_element(density.begin(), density.end()) - density.begin());
        std::size_t other = lead;
        std::size_t best = 0;
        for(std::size_t i = 0; i < kBins; ++i) {
            const auto dist = i >= lead ? (i - lead) : (lead - i);
            if(dist >= kBins / 5 && density[i] > best) {
                best = density[i];
                other = i;
            }
        }
        if(best >= std::max<std::size_t>(3, count / 50) && density[lead] + best >= count / 2) {
            const auto center = [&](std::size_t bin) {
                double s = 0.0;
                const std::size_t b0 = bin > 0 ? bin - 1 : 0;
                const std::size_t b1 = std::min(bin + 1, kBins - 1);
                for(std::size_t j = b0; j <= b1; ++j) {
                    s += sums[j];
                }
                return s / static_cast<double>(density[bin]);
            };
            const double hiMode = center(std::max(lead, other));
            const double loMode = center(std::min(lead, other));
            if(hiMode > loMode) {
                m.vTopVolts = hiMode;
                m.vBaseVolts = loMode;
                m.amplitudeVolts = hiMode - loMode;
                m.bimodal = true;
            }
        }
    }

    const double amp = m.amplitudeVolts;
    if(amp <= 1e-6) {
        return m;
    }
    const double mid = m.vBaseVolts + 0.5 * amp;
    const double low10 = m.vBaseVolts + 0.1 * amp;
    const double high90 = m.vBaseVolts + 0.9 * amp;
    const double hyst = 0.06 * amp;

    double beginRise = -1.0, beginFall = -1.0;
    double pendingRise = -1.0, pendingFall = -1.0;
    double firstRise = -1.0, lastRise = -1.0;
    double firstFall = -1.0, lastFall = -1.0;
    double riseSum = 0.0, fallSum = 0.0, posSum = 0.0, periodSum = 0.0, dutySum = 0.0;
    std::size_t riseCnt = 0, fallCnt = 0, posCnt = 0, periodCnt = 0, dutyCnt = 0;
    double posWidth = -1.0;

    double a = sampleAt(0);
    bool upArmed = a <= mid - hyst;
    bool downArmed = a >= mid + hyst;
    for(std::size_t i = 1; i < count; ++i) {
        const double b = sampleAt(i);
        const double idx = static_cast<double>(i);

        const double loUp = crossingFrac(a, b, low10, idx, true);
        const double hiDown = crossingFrac(a, b, high90, idx, false);
        if(loUp >= 0.0) beginRise = loUp;
        if(hiDown >= 0.0) beginFall = hiDown;

        const double hiUp = crossingFrac(a, b, high90, idx, true);
        const double loDown = crossingFrac(a, b, low10, idx, false);
        if(hiUp >= 0.0 && beginRise >= 0.0) {
            riseSum += (hiUp - beginRise);
            ++riseCnt;
            beginRise = -1.0;
        }
        if(loDown >= 0.0 && beginFall >= 0.0) {
            fallSum += (loDown - beginFall);
            ++fallCnt;
            beginFall = -1.0;
        }
        if(b < low10) beginRise = -1.0;
        if(b > high90) beginFall = -1.0;

        const double up = crossingFrac(a, b, mid, idx, true);
        const double down = crossingFrac(a, b, mid, idx, false);
        if(up >= 0.0 && upArmed && pendingRise < 0.0) pendingRise = up;
        if(down >= 0.0 && downArmed && pendingFall < 0.0) pendingFall = down;

        if(b >= mid + hyst) {
            downArmed = true;
            pendingFall = -1.0;
            if(pendingRise >= 0.0) {
                const double t = pendingRise;
                if(firstRise < 0.0) firstRise = t;
                const double negWidth = lastFall > lastRise ? (t - lastFall) : -1.0;
                if(lastRise >= 0.0) {
                    const double per = t - lastRise;
                    periodSum += per;
                    ++periodCnt;
                    if(posWidth >= 0.0 && negWidth >= 0.0 && per > 0.0) {
                        dutySum += posWidth / per;
                        ++dutyCnt;
                    }
                }
                lastRise = t;
                pendingRise = -1.0;
                upArmed = false;
            }
        }
        if(b <= mid - hyst) {
            upArmed = true;
            pendingRise = -1.0;
            if(pendingFall >= 0.0) {
                const double t = pendingFall;
                if(firstFall < 0.0) firstFall = t;
                posWidth = lastRise > lastFall ? (t - lastRise) : -1.0;
                if(posWidth >= 0.0) {
                    posSum += posWidth;
                    ++posCnt;
                }
                lastFall = t;
                pendingFall = -1.0;
                downArmed = false;
            }
        }
        a = b;
    }

    if(riseCnt > 0) m.riseTimeSeconds = (riseSum / static_cast<double>(riseCnt)) * dt;
    if(fallCnt > 0) m.fallTimeSeconds = (fallSum / static_cast<double>(fallCnt)) * dt;

    double cycleStart = firstRise;
    double cycleEnd = lastRise;
    if(periodCnt == 0 && lastFall > firstFall) {
        periodSum = lastFall - firstFall;
        periodCnt = 1;
        cycleStart = firstFall;
        cycleEnd = lastFall;
        if(posCnt > 0 && periodSum > 0.0) {
            dutySum = (posSum / static_cast<double>(posCnt)) / periodSum;
            dutyCnt = 1;
        }
    }

    if(periodCnt > 0 && periodSum > 0.0) {
        m.periodSeconds = (periodSum / static_cast<double>(periodCnt)) * dt;
        m.frequencyHz = 1.0 / m.periodSeconds;
        /* Exact fractional-cycle integration for cycleMean / cycleRms (IEEE 181). */
        if(cycleStart >= 0.0 && cycleEnd > cycleStart) {
            const auto startIdx = static_cast<std::size_t>(cycleStart);
            double area = 0.0;
            double sqArea = 0.0;
            for(std::size_t i = startIdx; i + 1 < count && static_cast<double>(i) < cycleEnd; ++i) {
                const double x = static_cast<double>(i);
                const double sa = sampleAt(i);
                const double sb = sampleAt(i + 1);
                const double from = std::max(cycleStart - x, 0.0);
                const double to = std::min(cycleEnd - x, 1.0);
                const double u = sa + from * (sb - sa);
                const double v = sa + to * (sb - sa);
                const double seg = to - from;
                area += seg * (u + v) * 0.5;
                sqArea += seg * (u * u + u * v + v * v) / 3.0;
            }
            const double dur = cycleEnd - cycleStart;
            if(dur > 0.0 && std::isfinite(area) && std::isfinite(sqArea)) {
                m.meanVolts = area / dur;
                m.rmsVolts = std::sqrt(std::max(0.0, sqArea / dur));
            }
        }
    }
    else if(firstRise >= 0.0 && firstFall >= 0.0 && std::abs(firstFall - firstRise) > 1e-6) {
        m.periodSeconds = 2.0 * std::abs(firstFall - firstRise) * dt;
        m.frequencyHz = 1.0 / m.periodSeconds;
    }
    if(posCnt > 0) {
        m.pulseWidthSeconds = (posSum / static_cast<double>(posCnt)) * dt;
    }
    if(dutyCnt > 0) {
        m.dutyCycle = std::clamp(dutySum / static_cast<double>(dutyCnt), 0.0, 1.0);
    }
    else if(posCnt > 0 && m.periodSeconds > 0.0) {
        m.dutyCycle = std::clamp(m.pulseWidthSeconds / m.periodSeconds, 0.0, 1.0);
    }
    return m;
}

template<typename SampleFn>
ComputedWaveformMetrics analyzeSampledSeries(std::size_t count, double dt, SampleFn sampleAt)
{
    return analyzeSampledSeriesEx(count, dt, sampleAt, false, sampleAt);
}

void applyAcCoupling(ComputedWaveformMetrics& m)
{
    const double dc = m.meanVolts;
    m.maxVolts -= dc;
    m.minVolts -= dc;
    m.vTopVolts -= dc;
    m.vBaseVolts -= dc;
    m.rmsVolts = std::sqrt(std::max(0.0, m.rmsVolts * m.rmsVolts - dc * dc));
    m.meanVolts = 0.0;
    const double rawDc = m.rawMeanVolts;
    m.rawRmsVolts = std::sqrt(std::max(0.0, m.rawRmsVolts * m.rawRmsVolts - rawDc * rawDc));
    m.rawMeanVolts = 0.0;
}

ComputedWaveformMetrics analyzeExternalChannel(const ExternalCaptureChannelView& capture,
                                               const ChannelState& channel)
{
    const double probe = probeRatioScale(channel.probeRatioIndex);
    const double sign = channel.invert ? -1.0 : 1.0;
    const double dt = 1.0 / capture.sampleRateHz;
    const double scale = (capture.voltsPerCode / 256.0) * sign * probe;
    const double off = capture.offsetVolts * sign * probe;
    const bool hasMax = capture.maximumSamples != nullptr;
    if(capture.sampleCount <= 16384U) {
        auto m = analyzeSampledSeriesEx(
            capture.sampleCount, dt,
            [&](std::size_t i) { return static_cast<double>(capture.samples[i]) * scale + off; },
            hasMax,
            [&](std::size_t i) { return static_cast<double>(capture.maximumSamples[i]) * scale + off; });
        if(capture.authoritativeMeasurements) {
            const double fullMean = capture.measurements.meanVolts * sign * probe;
            const double fullRms = capture.measurements.rmsVolts * probe;
            const double fullVpp = std::max(0.0, capture.measurements.peakToPeakVolts * probe);
            if(std::isfinite(fullMean) && std::isfinite(fullRms) && std::isfinite(fullVpp)) {
                m.valid = true;
                m.meanVolts = fullMean;
                m.rawMeanVolts = fullMean;
                m.rmsVolts = fullRms;
                m.rawRmsVolts = fullRms;
                if(fullVpp <= 0.0) {
                    m.maxVolts = fullMean;
                    m.minVolts = fullMean;
                }
                else if(fullVpp > m.peakToPeakVolts) {
                    const double halfDelta = 0.5 * (fullVpp - m.peakToPeakVolts);
                    m.maxVolts += halfDelta;
                    m.minVolts -= halfDelta;
                }
                else if(m.peakToPeakVolts > fullVpp * 1.02) {
                    m.maxVolts = fullMean + 0.5 * fullVpp;
                    m.minVolts = fullMean - 0.5 * fullVpp;
                }
                m.peakToPeakVolts = fullVpp;
                m.amplitudeVolts = fullVpp;
            }
            if(capture.measurements.frequencyHz > 0.0 && std::isfinite(capture.measurements.frequencyHz)) {
                m.frequencyHz = capture.measurements.frequencyHz;
                m.periodSeconds = 1.0 / m.frequencyHz;
            }
            else {
                m.frequencyHz = 0.0;
                m.periodSeconds = 0.0;
            }
        }
        if(channel.coupling == Coupling::AC) {
            applyAcCoupling(m);
        }
        if(!capture.authoritativeMeasurements && m.frequencyHz <= 0.0 && capture.measurements.frequencyHz > 0.0) {
            m.frequencyHz = capture.measurements.frequencyHz;
            m.periodSeconds = 1.0 / m.frequencyHz;
        }
        return m;
    }

    /* Deep capture (> 16,384 samples): analyze a contiguous full-rate (stride = 1, zero aliasing)
       8,192-sample window centered at the trigger for edge timing, and merge exact full-rate
       aggregates from capture.measurements so Vpp/RMS/Mean/Frequency never alias or miss glitches. */
    const std::size_t winLen = std::min<std::size_t>(capture.sampleCount, 8192U);
    const std::size_t winStart = (capture.sampleCount - winLen) / 2U;
    auto m = analyzeSampledSeriesEx(
        winLen, dt,
        [&](std::size_t i) { return static_cast<double>(capture.samples[winStart + i]) * scale + off; },
        hasMax,
        [&](std::size_t i) { return static_cast<double>(capture.maximumSamples[winStart + i]) * scale + off; });
    if(capture.measurements.peakToPeakVolts > 0.0) {
        const double fullMean = capture.measurements.meanVolts * sign * probe;
        const double fullRms = capture.measurements.rmsVolts * probe;
        const double fullVpp = capture.measurements.peakToPeakVolts * probe;
        if(fullVpp > m.peakToPeakVolts) {
            const double halfDelta = 0.5 * (fullVpp - m.peakToPeakVolts);
            m.maxVolts += halfDelta;
            m.minVolts -= halfDelta;
            m.peakToPeakVolts = fullVpp;
        }
        m.meanVolts = fullMean;
        m.rawMeanVolts = fullMean;
        m.rmsVolts = fullRms;
        m.rawRmsVolts = fullRms;
    }
    if(channel.coupling == Coupling::AC) {
        applyAcCoupling(m);
    }
    if(capture.measurements.frequencyHz > 0.0) {
        m.frequencyHz = capture.measurements.frequencyHz;
        m.periodSeconds = 1.0 / m.frequencyHz;
    }
    return m;
}

ComputedWaveformMetrics analyzeMathMetrics(const ScopeModel& model)
{
    const auto op = model.mathOperation();
    const std::size_t srcA = model.mathSourceA();
    const std::size_t srcB = model.mathSourceB();
    if(const auto* ext = model.externalCapture(); ext != nullptr && srcA < ext->channelCount &&
       ext->channels[srcA].samples != nullptr && ext->channels[srcA].sampleCount >= 2U &&
       ext->channels[srcA].sampleRateHz > 0.0) {
        const auto& capA = ext->channels[srcA];
        const bool hasB = (srcB < ext->channelCount && ext->channels[srcB].samples != nullptr &&
                           ext->channels[srcB].sampleCount >= 2U && ext->channels[srcB].sampleRateHz > 0.0);
        const std::size_t commonCount = hasB ? std::min(capA.sampleCount, ext->channels[srcB].sampleCount)
                                             : capA.sampleCount;
        const std::size_t winLen = std::min<std::size_t>(commonCount, 2048U);
        const std::size_t winStart = (commonCount - winLen) / 2U;
        const double dt = 1.0 / capA.sampleRateHz;

        const auto makeExtReader = [&](std::size_t ch) {
            const auto& cap = ext->channels[ch];
            const auto& cfg = model.channels()[ch];
            const bool isGnd = (cfg.coupling == Coupling::GND);
            const double probe = probeRatioScale(cfg.probeRatioIndex);
            const double sign = cfg.invert ? -1.0 : 1.0;
            const double scale = isGnd ? 0.0 : (cap.voltsPerCode / 256.0) * sign * probe;
            double acShift = 0.0;
            if(!isGnd && cfg.coupling == Coupling::AC && !ext->preProcessedAc) {
                if(std::isfinite(cap.measurements.meanVolts) &&
                   (cap.measurements.peakToPeakVolts > 0.0 || cap.measurements.rmsVolts > 0.0)) {
                    acShift = cap.measurements.meanVolts;
                }
                else if(cap.samples != nullptr && cap.sampleCount > 0U) {
                    const std::size_t cLen = std::min(winLen, cap.sampleCount);
                    const std::size_t cStart = (cap.sampleCount - cLen) / 2U;
                    double rawSum = 0.0;
                    for(std::size_t k = 0; k < cLen; ++k) {
                        rawSum += static_cast<double>(cap.samples[cStart + k]) * (cap.voltsPerCode / 256.0) +
                                  cap.offsetVolts;
                    }
                    acShift = rawSum / static_cast<double>(cLen);
                }
            }
            const double off = isGnd ? 0.0 : (cap.offsetVolts - acShift) * sign * probe;
            const std::int16_t* samples = cap.samples;
            const std::size_t count = cap.sampleCount;
            return [=](std::size_t idx) -> double {
                if(samples == nullptr || count == 0U) return 0.0;
                const std::size_t ci = std::min(idx, count - 1U);
                return static_cast<double>(samples[ci]) * scale + off;
            };
        };
        const auto readA = makeExtReader(srcA);
        const auto readB = makeExtReader(hasB ? srcB : srcA);

        if(op == MathOperation::Integrate) {
            std::array<double, 2048> raw{};
            std::array<double, 2048> integrated{};
            double mean = 0.0;
            for(std::size_t i = 0; i < winLen; ++i) {
                raw[i] = readA(winStart + i);
                mean += raw[i];
            }
            mean /= static_cast<double>(winLen);
            double acc = 0.0;
            integrated[0] = 0.0;
            for(std::size_t i = 1; i < winLen; ++i) {
                acc += 0.5 * ((raw[i - 1U] - mean) + (raw[i] - mean)) * dt;
                integrated[i] = acc;
            }
            return analyzeSampledSeries(winLen, dt, [&](std::size_t i) { return integrated[i]; });
        }
        return analyzeSampledSeries(winLen, dt, [&](std::size_t i) -> double {
            const std::size_t idx = winStart + i;
            const double a = readA(idx);
            const double b = hasB ? readB(idx) : 0.0;
            switch(op) {
                case MathOperation::Add: return a + b;
                case MathOperation::Subtract: return a - b;
                case MathOperation::Multiply: return a * b;
                case MathOperation::Invert: return -a;
                case MathOperation::Divide: {
                    const double denom = std::fabs(b) < 1e-6 ? (b < 0.0 ? -1e-6 : 1e-6) : b;
                    return std::clamp(a / denom, -1e6, 1e6);
                }
                case MathOperation::Abs: return std::fabs(a);
                case MathOperation::Sqrt: return std::sqrt(std::max(0.0, a));
                case MathOperation::Differentiate: {
                    const std::size_t iPrev = (idx > 0U) ? (idx - 1U) : idx;
                    const std::size_t iNext = std::min(idx + 1U, capA.sampleCount - 1U);
                    const double spanDt = static_cast<double>(std::max<std::size_t>(1U, iNext - iPrev)) * dt;
                    return (readA(iNext) - readA(iPrev)) / spanDt;
                }
                case MathOperation::Integrate:
                case MathOperation::Fft: return 0.0;
            }
            return 0.0;
        });
    }

    /* Offline simulation: evaluate M1 over a fixed, Timebase- and Y-scale-independent physical
       window spanning exact integer cycles of the source signal(s). */
    const bool unary = (op == MathOperation::Invert || op == MathOperation::Abs ||
                        op == MathOperation::Sqrt || op == MathOperation::Differentiate ||
                        op == MathOperation::Integrate);
    const double fA = std::max(1.0, model.channels()[srcA].frequencyHz);
    const double fB = unary ? fA : std::max(1.0, model.channels()[srcB].frequencyHz);
    const double fMin = std::min(fA, fB);
    double windowSec = 4.0 / fMin;
    if(!unary && fMin >= 2.0e5 && std::max(fA, fB) <= 2.0e6 &&
       std::fabs(std::fmod(fA, 2.5e5)) < 1.0 && std::fabs(std::fmod(fB, 2.5e5)) < 1.0) {
        windowSec = 8.0e-6; /* Exact integer cycles of 1 MHz, 750 kHz, 500 kHz, 250 kHz. */
    }
    constexpr std::size_t kMathSamples = 2048U;
    const double dt = windowSec / static_cast<double>(kMathSamples - 1U);
    return analyzeSampledSeries(kMathSamples, dt, [&](std::size_t i) {
        return model.sampleVoltage(kChannelCount, static_cast<double>(i) * dt);
    });
}

} // namespace

MeasurementValues ScopeModel::measurements(std::size_t ch) const
{
    if(ch == kChannelCount) {
        if(!mathEnabled() || mathOperation() == MathOperation::Fft) {
            return {};
        }
        const auto m = analyzeMathMetrics(*this);
        return {m.frequencyHz, m.peakToPeakVolts, m.rmsVolts, m.meanVolts};
    }
    if(ch >= kChannelCount) {
        return {};
    }
    const auto& channel = channels()[ch];
    const double probe = probeRatioScale(channel.probeRatioIndex);
    const double sign = channel.invert ? -1.0 : 1.0;
    if(externalCaptureActive_ && ch < externalCapture_.channelCount) {
        if(channel.coupling == Coupling::GND) {
            return {};
        }
        const auto& capture = externalCapture_.channels[ch];
        if(capture.samples != nullptr && capture.sampleCount >= 2 && capture.sampleRateHz > 0.0) {
            const auto m = analyzeExternalChannel(capture, channel);
            return {m.frequencyHz, m.peakToPeakVolts, m.rmsVolts, m.meanVolts};
        }
        auto ext = capture.measurements;
        ext.peakToPeakVolts *= probe;
        ext.rmsVolts *= probe;
        ext.meanVolts *= sign * probe;
        if(channel.coupling == Coupling::AC) {
            ext.rmsVolts = std::sqrt(std::max(0.0, ext.rmsVolts * ext.rmsVolts - ext.meanVolts * ext.meanVolts));
            ext.meanVolts = 0.0;
        }
        return ext;
    }
    const auto coupling = currentTrace().coupling[ch];
    if(coupling == Coupling::GND) {
        return {};
    }
    double meanSquare = 0.5;
    double peakToPeak = 2.0;
    switch(channel.waveform) {
        case Waveform::Sine: break;
        case Waveform::Square: meanSquare = 1.0; break;
        case Waveform::Triangle: meanSquare = 1.0 / 3.0; break;
        case Waveform::Pulse:
            meanSquare = kSimulationPulseDuty +
                (1.0 - kSimulationPulseDuty) * kSimulationPulseLow * kSimulationPulseLow;
            peakToPeak = 1.0 - kSimulationPulseLow;
            break;
    }
    double mean = waveMean(channel.waveform);
    if(coupling == Coupling::AC) {
        meanSquare -= mean * mean;
        mean = 0.0;
    }
    const double amplitude = channel.peakToPeakVolts * 0.5 * probe;
    return {channel.frequencyHz, peakToPeak * amplitude, std::sqrt(std::max(0.0, meanSquare)) * amplitude,
            mean * amplitude * sign};
}

MeasurementValues ScopeModel::rawMeasurements(std::size_t ch) const
{
    if(externalCaptureActive_ && ch < externalCapture_.channelCount) {
        const auto& channel = channels()[ch];
        if(channel.coupling == Coupling::GND) {
            return {};
        }
        const auto& capture = externalCapture_.channels[ch];
        if(capture.samples != nullptr && capture.sampleCount >= 2 && capture.sampleRateHz > 0.0) {
            const auto m = analyzeExternalChannel(capture, channel);
            return {m.frequencyHz, m.peakToPeakVolts, m.rawRmsVolts, m.rawMeanVolts};
        }
    }
    return measurements(ch);
}

StateLevelsSummary ScopeModel::stateLevels(std::size_t ch) const
{
    if(externalCaptureActive_ && ch < externalCapture_.channelCount) {
        const auto& channel = channels()[ch];
        if(channel.coupling == Coupling::GND) {
            return {0.0, 0.0, false, true};
        }
        const auto& capture = externalCapture_.channels[ch];
        if(capture.samples != nullptr && capture.sampleCount >= 2 && capture.sampleRateHz > 0.0) {
            const auto m = analyzeExternalChannel(capture, channel);
            return {m.vTopVolts, m.vBaseVolts, m.bimodal, m.valid};
        }
    }
    return {};
}

bool ScopeModel::ingestExternalCapture(const ExternalCaptureView& capture)
{
    if(capture.channelCount == 0 || capture.channelCount > kChannelCount || capture.revision == 0 ||
       !std::isfinite(capture.triggerTimeSeconds)) {
        return false;
    }
    std::array<double, kChannelCount> means{};
    for(std::size_t channel = 0; channel < capture.channelCount; ++channel) {
        const auto& view = capture.channels[channel];
        if(view.samples == nullptr || view.sampleCount == 0 || view.firstSample < 0 ||
           !std::isfinite(view.sampleRateHz) || view.sampleRateHz <= 0.0 ||
           !std::isfinite(view.voltsPerCode) || view.voltsPerCode <= 0.0 ||
           !std::isfinite(view.offsetVolts)) {
            return false;
        }
        const double loV = -32768.0 * (view.voltsPerCode / 256.0) + view.offsetVolts;
        const double hiV = 32767.0 * (view.voltsPerCode / 256.0) + view.offsetVolts;
        if(!std::isfinite(loV) || !std::isfinite(hiV) || !std::isfinite(hiV - loV) ||
           !std::isfinite(loV * loV) || !std::isfinite(hiV * hiV)) {
            return false;
        }
        if(view.sampleCount > 16384U &&
           (view.measurements.peakToPeakVolts > 0.0 || view.measurements.rmsVolts > 0.0 ||
            view.measurements.meanVolts != 0.0)) {
            /* Use exact full-rate mean already computed by the deep-memory producer. */
            means[channel] = view.measurements.meanVolts;
        }
        else {
            double sumQ = 0.0;
            for(std::size_t i = 0; i < view.sampleCount; ++i) {
                sumQ += static_cast<double>(view.samples[i]);
            }
            means[channel] = (sumQ / static_cast<double>(view.sampleCount)) * (view.voltsPerCode / 256.0) + view.offsetVolts;
        }
    }
    externalCapture_ = capture;
    externalCaptureMeanVolts_ = means;
    externalCaptureActive_ = true;
    ++waveformRevision_;
    ++statusHeaderRevision_;
    updateMeasurementStatistics();
    return true;
}

void ScopeModel::clearExternalCapture()
{
    if(!externalCaptureActive_) {
        return;
    }
    externalCapture_ = {};
    externalCaptureMeanVolts_ = {};
    externalCaptureActive_ = false;
    externalHistoryOldest_ = 0;
    externalHistoryLatest_ = 0;
    externalHistoryCurrent_ = 0;
    ++waveformRevision_;
    ++statusHeaderRevision_;
}

void ScopeModel::setExternalRollSampleOffset(std::size_t sampleOffset)
{
    if(!externalCaptureActive_) {
        return;
    }
    if(externalCapture_.rollSampleOffset != sampleOffset) {
        externalCapture_.rollSampleOffset = sampleOffset;
        ++waveformRevision_;
    }
}

double ScopeModel::measurementValue(std::size_t ch, MeasurementType type) const
{
    if(ch >= kTraceCount || (ch == kChannelCount && (!mathEnabled() || mathOperation() == MathOperation::Fft))) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    if(ch < kChannelCount) {
        const auto coupling = externalCaptureActive_ ? channels()[ch].coupling : currentTrace().coupling[ch];
        if(coupling == Coupling::GND) {
            return std::numeric_limits<double>::quiet_NaN();
        }
    }

    const auto pickFromMetrics = [type](const ComputedWaveformMetrics& m) -> double {
        if(!m.valid) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        switch(type) {
            case MeasurementType::Frequency:
                return m.frequencyHz > 0.0 ? m.frequencyHz : std::numeric_limits<double>::quiet_NaN();
            case MeasurementType::Period:
                return m.periodSeconds > 0.0 ? m.periodSeconds : std::numeric_limits<double>::quiet_NaN();
            case MeasurementType::PeakToPeak: return m.peakToPeakVolts;
            case MeasurementType::Maximum: return m.maxVolts;
            case MeasurementType::Minimum: return m.minVolts;
            case MeasurementType::Amplitude: return m.amplitudeVolts;
            case MeasurementType::Rms: return m.rmsVolts;
            case MeasurementType::Mean: return m.meanVolts;
            case MeasurementType::RiseTime: return m.riseTimeSeconds;
            case MeasurementType::FallTime: return m.fallTimeSeconds;
            case MeasurementType::DutyCycle: return m.dutyCycle;
            case MeasurementType::PulseWidth: return m.pulseWidthSeconds;
        }
        return std::numeric_limits<double>::quiet_NaN();
    };

    if(ch == kChannelCount) {
        return pickFromMetrics(analyzeMathMetrics(*this));
    }

    const auto& channel = channels()[ch];
    const double probe = probeRatioScale(channel.probeRatioIndex);

    if(externalCaptureActive_ && ch < externalCapture_.channelCount) {
        const auto& capture = externalCapture_.channels[ch];
        if(capture.samples != nullptr && capture.sampleCount >= 2 && capture.sampleRateHz > 0.0) {
            return pickFromMetrics(analyzeExternalChannel(capture, channel));
        }
        /* Short-capture (<2 samples) aggregate fallback consistent with measurements(). */
        const auto agg = measurements(ch);
        switch(type) {
            case MeasurementType::Frequency:
                return agg.frequencyHz > 0.0 ? agg.frequencyHz : std::numeric_limits<double>::quiet_NaN();
            case MeasurementType::Period:
                return agg.frequencyHz > 0.0 ? (1.0 / agg.frequencyHz) : std::numeric_limits<double>::quiet_NaN();
            case MeasurementType::PeakToPeak: return agg.peakToPeakVolts;
            case MeasurementType::Rms: return agg.rmsVolts;
            case MeasurementType::Mean: return agg.meanVolts;
            default: return std::numeric_limits<double>::quiet_NaN();
        }
    }

    /* Simulated analog channel: exact analytical metrics matching rendered trace. */
    const auto coupling = currentTrace().coupling[ch];
    const auto values = measurements(ch);
    const double halfVpp = channel.peakToPeakVolts * 0.5 * probe;
    const double rawHigh = 1.0;
    const double rawLow = channel.waveform == Waveform::Pulse ? kSimulationPulseLow : -1.0;
    const double dcShift = coupling == Coupling::AC ? waveMean(channel.waveform) : 0.0;
    double maxVolts = (rawHigh - dcShift) * halfVpp;
    double minVolts = (rawLow - dcShift) * halfVpp;
    if(channel.invert) {
        const double oldMax = maxVolts;
        maxVolts = -minVolts;
        minVolts = -oldMax;
    }
    const double freq = values.frequencyHz;
    const double baseDuty = channel.waveform == Waveform::Pulse ? kSimulationPulseDuty : 0.5;
    const double duty = channel.invert ? (1.0 - baseDuty) : baseDuty;
    const double riseTime = [&]() {
        if(freq <= 0.0) return std::numeric_limits<double>::quiet_NaN();
        switch(channel.waveform) {
            case Waveform::Sine: return std::asin(0.8) / (kPi * freq);
            case Waveform::Triangle: return 0.4 / freq;
            case Waveform::Square: return 0.01 / freq;
            case Waveform::Pulse: return 0.02 / freq;
        }
        return std::numeric_limits<double>::quiet_NaN();
    }();
    switch(type) {
        case MeasurementType::Frequency: return freq;
        case MeasurementType::Period: return freq > 0.0 ? 1.0 / freq : std::numeric_limits<double>::quiet_NaN();
        case MeasurementType::PeakToPeak: return values.peakToPeakVolts;
        case MeasurementType::Maximum: return maxVolts;
        case MeasurementType::Minimum: return minVolts;
        case MeasurementType::Amplitude: return maxVolts - minVolts;
        case MeasurementType::Rms: return values.rmsVolts;
        case MeasurementType::Mean: return values.meanVolts;
        case MeasurementType::RiseTime: return riseTime;
        case MeasurementType::FallTime: return riseTime;
        case MeasurementType::DutyCycle: return duty;
        case MeasurementType::PulseWidth: return freq > 0.0 ? duty / freq : std::numeric_limits<double>::quiet_NaN();
    }
    return std::numeric_limits<double>::quiet_NaN();
}

void ScopeModel::updateMeasurementStatistics()
{
    for(auto& result : settings_.measurementResults) {
        const double value = measurementValue(result.source, result.type);
        result.current = value;
        if(!std::isfinite(value)) {
            result.valid = false;
            continue;
        }
        result.valid = true;
        ++result.count;
        if(result.count == 1) {
            result.mean = value;
            result.minimum = value;
            result.maximum = value;
            result.standardDeviation = 0.0;
            result.sumSquaredDelta = 0.0;
            continue;
        }
        const double delta = value - result.mean;
        result.mean += delta / static_cast<double>(result.count);
        result.sumSquaredDelta += delta * (value - result.mean);
        result.minimum = std::min(result.minimum, value);
        result.maximum = std::max(result.maximum, value);
        result.standardDeviation = std::sqrt(result.sumSquaredDelta / static_cast<double>(result.count - 1));
    }
}

} // namespace freescope
