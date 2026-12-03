#include "scope_model.hpp"

#include "core_fft.hpp"
#include "scope_format.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <limits>
#include <tuple>

namespace freescope {
namespace {

double probeRatioScale(int index)
{
    constexpr std::array<double, 4> scales{1.0, 10.0, 100.0, 1000.0};
    return scales[static_cast<std::size_t>(std::clamp(index, 0, 3))];
}

constexpr std::array<double, 9> kVoltsPerDivision{
    0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0,
};
constexpr std::array<double, kTimebaseCount> kSecondsPerDivision{
    20e-9, 50e-9, 100e-9, 200e-9, 500e-9, 1e-6,
    2e-6, 5e-6, 10e-6, 20e-6, 50e-6, 100e-6,
    200e-6, 500e-6, 1e-3, 2e-3, 5e-3, 10e-3,
    20e-3, 50e-3, 100e-3, 200e-3, 500e-3,
};
constexpr std::array<double, 7> kSimulationSpectrumSpansHz{
    100e3, 200e3, 500e3, 1e6, 2e6, 5e6, 10e6,
};
constexpr double kSimulationSamplesPerDivision = 250;
constexpr double kSimulationRecordLength = 2500;
constexpr std::string_view kSimulationBandwidth20MHz = "20 MHz";
constexpr std::string_view kSimulationBandwidth200MHz = "200 MHz";
constexpr double kSimulationPulseDuty = 0.22;
constexpr double kSimulationPulseLow = -0.25;
constexpr double kSimulationDriftRate = 0.37e-6;
constexpr double kSimulationCommonPeriod = 4e-6;
constexpr int kHorizontalDivisions = 10;
constexpr double kPi = 3.14159265358979323846;
constexpr double kTau = 2.0 * kPi;

constexpr std::array<std::pair<MenuPage, std::string_view>, 11> kPages{{
    {MenuPage::Vertical, "Vertical"}, {MenuPage::Horizontal, "Horizontal"},
    {MenuPage::Trigger, "Trigger"}, {MenuPage::Acquisition, "Acquisition"},
    {MenuPage::Measurement, "Measurement"}, {MenuPage::Cursor, "Cursor"},
    {MenuPage::Spectrum, "Spectrum"}, {MenuPage::Math, "Math"},
    {MenuPage::Bus, "Bus"}, {MenuPage::Settings, "Settings"}, {MenuPage::SaveRecall, "Save/Recall"},
}};

int nearestTimebaseIndex(double seconds)
{
    int closest = 0;
    double closestError = std::numeric_limits<double>::infinity();
    for(std::size_t i = 0; i < kSecondsPerDivision.size(); ++i) {
        const double error = std::abs(std::log(kSecondsPerDivision[i] / seconds));
        if(error < closestError) {
            closest = static_cast<int>(i);
            closestError = error;
        }
    }
    return closest;
}

} // namespace

std::string_view ScopeModel::pageName(MenuPage page)
{
    const auto item = std::find_if(kPages.begin(), kPages.end(), [page](const auto& entry) {
        return entry.first == page;
    });
    return item == kPages.end() ? std::string_view{} : item->second;
}

std::string_view ScopeModel::modeName(CaptureMode mode)
{
    switch(mode) {
        case CaptureMode::Auto: return "Auto";
        case CaptureMode::Normal: return "Normal";
        case CaptureMode::Single: return "Single";
    }
    return {};
}

namespace {

double waveMean(Waveform waveform)
{
    return waveform == Waveform::Pulse ?
        kSimulationPulseDuty + (1.0 - kSimulationPulseDuty) * kSimulationPulseLow : 0.0;
}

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

std::uint32_t channelBit(std::size_t ch)
{
    return std::uint32_t{1} << ch;
}

int boundedStep(int index, int steps, int count)
{
    return index + std::clamp(steps, -index, count - 1 - index);
}

std::string_view measurementTypeName(MeasurementType type)
{
    constexpr std::array<std::string_view, 12> names{
        "Frequency", "Period", "Peak-to-peak", "Maximum", "Minimum", "Amplitude", "RMS", "Mean",
        "Rise time", "Fall time", "Duty cycle", "Pulse width",
    };
    return names[static_cast<std::size_t>(type)];
}

FixedString<63> formatMeasurementValue(MeasurementType type, double value)
{
    switch(type) {
        case MeasurementType::Frequency: return format::frequency(value);
        case MeasurementType::Period:
        case MeasurementType::RiseTime:
        case MeasurementType::FallTime:
        case MeasurementType::PulseWidth: return format::time(value);
        case MeasurementType::DutyCycle: {
            FixedString<63> output;
            output.format("%.3f%%", value * 100.0);
            return output;
        }
        case MeasurementType::PeakToPeak:
        case MeasurementType::Maximum:
        case MeasurementType::Minimum:
        case MeasurementType::Amplitude:
        case MeasurementType::Rms:
        case MeasurementType::Mean: return format::voltage(value);
    }
    return {};
}

} // namespace

bool ChannelState::operator==(const ChannelState& other) const
{
    return std::tie(name, color.red, color.green, color.blue, waveform, voltsPerDivision,
                    offsetDivisions, peakToPeakVolts, frequencyHz, phaseRadians, scaleIndex,
                    probeRatioIndex, enabled, acCoupled, terminatedAtFiftyOhms, bandwidthLimit,
                    offsetVolts, invert, label, skewSeconds, coupling, bandwidth) ==
        std::tie(other.name, other.color.red, other.color.green, other.color.blue, other.waveform,
                 other.voltsPerDivision, other.offsetDivisions, other.peakToPeakVolts,
                 other.frequencyHz, other.phaseRadians, other.scaleIndex, other.probeRatioIndex,
                 other.enabled, other.acCoupled, other.terminatedAtFiftyOhms, other.bandwidthLimit,
                 other.offsetVolts, other.invert, other.label, other.skewSeconds, other.coupling,
                 other.bandwidth);
}

bool MeasurementResult::operator==(const MeasurementResult& other) const
{
    const auto same = [](double lhs, double rhs) {
        return lhs == rhs || (std::isnan(lhs) && std::isnan(rhs));
    };
    return source == other.source && type == other.type && same(current, other.current) &&
        same(mean, other.mean) && same(minimum, other.minimum) && same(maximum, other.maximum) &&
        same(standardDeviation, other.standardDeviation) && count == other.count && valid == other.valid &&
        same(sumSquaredDelta, other.sumSquaredDelta);
}

bool DisplaySettingsState::operator==(const DisplaySettingsState& other) const
{
    return std::tie(intensity, persistence, gridIntensity, traceStyle, backlight) ==
        std::tie(other.intensity, other.persistence, other.gridIntensity, other.traceStyle, other.backlight);
}

bool ScopeModel::AnalysisObject::operator==(const AnalysisObject& other) const
{
    return kind == other.kind && index == other.index;
}

ScopeModel::Settings::Settings()
    : channels{{
          {"CH1", {255, 235, 0}, Waveform::Sine, 0.1, 0.0, 0.8, 1.0e6, 0.0, 3, 0,
           true, false, true, false, 0.0, false, {}, 0.0, Coupling::DC, Bandwidth::Full},
          {"CH2", {48, 240, 48}, Waveform::Sine, 0.2, 0.0, 1.2, 0.75e6, 0.7, 4, 0,
           true, false, true, false, 0.0, false, {}, 0.0, Coupling::DC, Bandwidth::Full},
          {"CH3", {255, 106, 0}, Waveform::Pulse, 0.05, 0.0, 0.5, 0.5e6, 1.4, 2, 0,
           true, false, false, false, 0.0, false, {}, 0.0, Coupling::DC, Bandwidth::Full},
          {"CH4", {138, 148, 255}, Waveform::Pulse, 0.2, 0.0, 0.6, 0.25e6, 2.1, 4, 0,
           false, false, false, false, 0.0, false, {}, 0.0, Coupling::DC, Bandwidth::Full},
      }}
{
    zoom.secondsPerDivision = zoom.widthFraction *
        kSecondsPerDivision[static_cast<std::size_t>(timebaseIndex)];
    zoomTimebaseIndex = nearestTimebaseIndex(zoom.secondsPerDivision);
    DiagramSetState initial;
    initial.name = "Diagram Set";
    initial.masks.push_back(2U);
    initial.masks.push_back(4U);
    initial.masks.push_back(1U);
    diagramSets.push_back(initial);
    diagramArrangements.push_back(DiagramArrangement::Auto);
}

bool ScopeModel::Settings::operator==(const Settings& other) const
{
    return
        std::tie(channels, captureMode, running, triggerSource, triggerRising, triggerLevel,
                 triggerDelay, triggerHoldoff, timebaseIndex, horizontalPosition, horizontalReference,
                 cursorX, cursorY, spectrumSpanIndex, spectrumWindow, measurementEnabled,
                 zoom.active, zoom.centerFraction, zoom.widthFraction, zoom.secondsPerDivision, diagramSets,
                 diagramArrangements,
                 activeDiagramSet, nextDiagramSetNumber, analysis, language, brightness, presetSlot,
                 historyFrame, acquisitionMode, averageCount, triggerType, triggerSlope, pulseCondition,
                 pulseWidthSeconds, triggerNoiseReject, measurementResults, measurementSource,
                 measurementType, cursorTrackWaveform, cursorTrackChannel, mathEnabled, mathOperation,
                 mathSourceA, mathSourceB, zoomTimebaseIndex, memoryDepth, spectrumFftSize,
                 spectrumAvgMode, triggerUpperLevel, triggerLowerLevel, xyMode, refEnabled, display, bus) ==
        std::tie(other.channels, other.captureMode, other.running, other.triggerSource,
                 other.triggerRising, other.triggerLevel, other.triggerDelay, other.triggerHoldoff,
                 other.timebaseIndex, other.horizontalPosition, other.horizontalReference,
                 other.cursorX, other.cursorY, other.spectrumSpanIndex, other.spectrumWindow,
                 other.measurementEnabled, other.zoom.active, other.zoom.centerFraction,
                 other.zoom.widthFraction, other.zoom.secondsPerDivision, other.diagramSets,
                 other.diagramArrangements, other.activeDiagramSet,
                 other.nextDiagramSetNumber, other.analysis, other.language, other.brightness,
                 other.presetSlot, other.historyFrame, other.acquisitionMode, other.averageCount,
                 other.triggerType, other.triggerSlope, other.pulseCondition, other.pulseWidthSeconds,
                 other.triggerNoiseReject, other.measurementResults, other.measurementSource,
                 other.measurementType, other.cursorTrackWaveform, other.cursorTrackChannel,
                 other.mathEnabled, other.mathOperation, other.mathSourceA, other.mathSourceB,
                 other.zoomTimebaseIndex, other.memoryDepth, other.spectrumFftSize,
                 other.spectrumAvgMode, other.triggerUpperLevel, other.triggerLowerLevel,
                 other.xyMode, other.refEnabled, other.display, other.bus);
}

ScopeModel::ScopeModel()
{
    resetAcquisition();
}

const std::array<ChannelState, kChannelCount>& ScopeModel::channels() const { return settings_.channels; }
const ChannelState& ScopeModel::selectedChannel() const { return channels()[selectedChannel_]; }
std::size_t ScopeModel::selectedChannelIndex() const { return selectedChannel_; }
MenuPage ScopeModel::page() const { return page_; }
CaptureMode ScopeModel::captureMode() const { return settings_.captureMode; }
bool ScopeModel::isRunning() const { return settings_.running; }
std::size_t ScopeModel::triggerSource() const { return settings_.triggerSource; }
bool ScopeModel::triggerRisingEdge() const { return settings_.triggerSlope != TriggerSlope::Falling; }
double ScopeModel::triggerLevelVolts() const { return settings_.triggerLevel; }
double ScopeModel::triggerUpperLevelVolts() const { return static_cast<double>(settings_.triggerUpperLevel); }
double ScopeModel::triggerLowerLevelVolts() const { return static_cast<double>(settings_.triggerLowerLevel); }
double ScopeModel::triggerDelaySeconds() const { return settings_.triggerDelay; }
double ScopeModel::secondsPerDivision() const { return kSecondsPerDivision[settings_.timebaseIndex]; }
double ScopeModel::horizontalPositionDivisions() const { return settings_.horizontalPosition; }
bool ScopeModel::xyMode() const { return settings_.xyMode; }
bool ScopeModel::rollModeActive() const { return settings_.running && secondsPerDivision() >= 100e-3; }
bool ScopeModel::refEnabled() const { return settings_.refEnabled && refValid_; }
bool ScopeModel::refValid() const { return refValid_; }

ScopeModel::RefScreenSpan ScopeModel::refScreenSpan() const
{
    RefScreenSpan out{};
    if(!refValid_ || !(refSpanSeconds_ > 0.0)) {
        return out;
    }
    const double curT0 = screenTime(0.0);
    const double curT1 = screenTime(1.0);
    const double curSpan = curT1 - curT0;
    if(!(curSpan > 0.0) || !std::isfinite(curT0) || !std::isfinite(curT1)) {
        return out;
    }
    const double refT0 = refStartTime_;
    const double refT1 = refStartTime_ + refSpanSeconds_;
    const double visT0 = std::max(curT0, refT0);
    const double visT1 = std::min(curT1, refT1);
    if(visT1 <= visT0) {
        return out;
    }
    out.visible = true;
    out.peakMode = refPeakMode_;
    out.x0Fraction = std::clamp((visT0 - curT0) / curSpan, 0.0, 1.0);
    out.x1Fraction = std::clamp((visT1 - curT0) / curSpan, 0.0, 1.0);
    const double uSpan = (visT1 - visT0) / refSpanSeconds_;
    const double totalSlots = refPeakMode_ ? static_cast<double>(kRefSampleCount / 2U)
                                           : static_cast<double>(kRefSampleCount);
    out.coveredSamples = uSpan * totalSlots;
    return out;
}

bool ScopeModel::sampleRefScreenRange(double screenFrac0, double screenFrac1,
                                      double& outLoDiv, double& outHiDiv) const
{
    outLoDiv = 0.0;
    outHiDiv = 0.0;
    if(!refValid_ || !(refSpanSeconds_ > 0.0) || !(refVoltageScale_ > 0.0) ||
       !std::isfinite(screenFrac0) || !std::isfinite(screenFrac1)) {
        return false;
    }
    if(screenFrac1 < screenFrac0) {
        std::swap(screenFrac0, screenFrac1);
    }
    const double tA = screenTime(std::clamp(screenFrac0, 0.0, 1.0));
    const double tB = screenTime(std::clamp(screenFrac1, 0.0, 1.0));
    const double refT0 = refStartTime_;
    const double refT1 = refStartTime_ + refSpanSeconds_;
    const double eps = std::max(refSpanSeconds_, std::fabs(refT0) + std::fabs(refT1)) * 1.0e-12;
    if(tB < refT0 - eps || tA > refT1 + eps) {
        return false;
    }
    const double cA = std::clamp(tA, refT0, refT1);
    const double cB = std::clamp(tB, refT0, refT1);
    const double u0 = std::clamp((cA - refT0) / refSpanSeconds_, 0.0, 1.0);
    const double u1 = std::clamp((cB - refT0) / refSpanSeconds_, 0.0, 1.0);
    const double codeToVolts = refVoltageScale_ / 32767.0;

    double loV = 0.0;
    double hiV = 0.0;
    if(refPeakMode_) {
        constexpr std::size_t kPairs = kRefSampleCount / 2U;
        constexpr double kPairsD = static_cast<double>(kPairs);
        const std::size_t b0 = std::min<std::size_t>(
            kPairs - 1U, static_cast<std::size_t>(std::floor(u0 * kPairsD)));
        std::size_t b1 = b0;
        if(u1 > u0) {
            const double scaledEnd = std::nextafter(u1 * kPairsD, 0.0);
            b1 = std::min<std::size_t>(
                kPairs - 1U, static_cast<std::size_t>(std::max(0.0, std::floor(scaledEnd))));
            if(b1 < b0) b1 = b0;
        }
        std::int16_t loCode = refSamples_[b0 * 2U];
        std::int16_t hiCode = refSamples_[b0 * 2U + 1U];
        for(std::size_t b = b0 + 1U; b <= b1; ++b) {
            loCode = std::min(loCode, refSamples_[b * 2U]);
            hiCode = std::max(hiCode, refSamples_[b * 2U + 1U]);
        }
        loV = static_cast<double>(loCode) * codeToVolts;
        hiV = static_cast<double>(hiCode) * codeToVolts;
    } else {
        auto interpVolts = [&](double pos) -> double {
            const double clamped = std::clamp(pos, 0.0, static_cast<double>(kRefSampleCount - 1U));
            const std::size_t i0 = static_cast<std::size_t>(clamped);
            const std::size_t i1 = std::min(i0 + 1U, kRefSampleCount - 1U);
            const double frac = clamped - static_cast<double>(i0);
            const double v0 = static_cast<double>(refSamples_[i0]) * codeToVolts;
            const double v1 = static_cast<double>(refSamples_[i1]) * codeToVolts;
            return v0 + (v1 - v0) * frac;
        };
        const double p0 = u0 * static_cast<double>(kRefSampleCount - 1U);
        const double p1 = u1 * static_cast<double>(kRefSampleCount - 1U);
        if(p1 - p0 <= 1.0) {
            const double v = interpVolts(0.5 * (p0 + p1));
            loV = v;
            hiV = v;
        } else {
            const double vStart = interpVolts(p0);
            const double vEnd = interpVolts(p1);
            loV = std::min(vStart, vEnd);
            hiV = std::max(vStart, vEnd);
            const std::size_t firstInt = static_cast<std::size_t>(std::ceil(p0));
            const std::size_t lastInt = std::min<std::size_t>(kRefSampleCount - 1U, static_cast<std::size_t>(std::floor(p1)));
            for(std::size_t idx = firstInt; idx <= lastInt; ++idx) {
                const double v = static_cast<double>(refSamples_[idx]) * codeToVolts;
                loV = std::min(loV, v);
                hiV = std::max(hiV, v);
            }
        }
    }

    constexpr std::array<double, 4> kProbeScales{1.0, 10.0, 100.0, 1000.0};
    const std::size_t ch = std::min<std::size_t>(refChannel_, kChannelCount - 1U);
    const auto& channel = channels()[ch];
    const double probe = kProbeScales[static_cast<std::size_t>(std::clamp(channel.probeRatioIndex, 0, 3))];
    const double scale = std::max(channel.voltsPerDivision * probe, 1e-12);
    const double capSign = refCapturedInverted_ ? -1.0 : 1.0;
    const double d0 = ((loV + channel.offsetVolts * probe) / scale) * capSign + channel.offsetDivisions;
    const double d1 = ((hiV + channel.offsetVolts * probe) / scale) * capSign + channel.offsetDivisions;
    if(!std::isfinite(d0) || !std::isfinite(d1)) {
        return false;
    }
    outLoDiv = std::clamp(std::min(d0, d1), -1000.0, 1000.0);
    outHiDiv = std::clamp(std::max(d0, d1), -1000.0, 1000.0);
    return true;
}

double ScopeModel::sampleRefDivisions(double fraction) const
{
    double lo = 0.0;
    double hi = 0.0;
    if(!sampleRefScreenRange(fraction, fraction, lo, hi)) {
        return 0.0;
    }
    return 0.5 * (lo + hi);
}
bool ScopeModel::cursorsEnabled() const { return hasAnalysis(AnalysisKind::Cursors); }
double ScopeModel::cursorOneFraction() const { return settings_.cursorX[0]; }
double ScopeModel::cursorTwoFraction() const { return settings_.cursorX[1]; }
double ScopeModel::cursorYVolts(int which) const
{
    const std::size_t index = which == 1 ? 1U : 0U;
    return settings_.cursorTrackWaveform ?
        sampleVoltage(settings_.cursorTrackChannel, screenTime(settings_.cursorX[index])) : settings_.cursorY[index];
}
bool ScopeModel::spectrumEnabled() const { return hasAnalysis(AnalysisKind::Spectrum); }
double ScopeModel::spectrumSpanHz() const { return kSimulationSpectrumSpansHz[settings_.spectrumSpanIndex]; }
SpectrumWindow ScopeModel::spectrumWindow() const { return settings_.spectrumWindow; }
SpectrumFftSize ScopeModel::spectrumFftSize() const { return settings_.spectrumFftSize; }
std::size_t ScopeModel::spectrumFftPointCount() const
{
    switch(settings_.spectrumFftSize) {
        case SpectrumFftSize::Pts1024: return 1024U;
        case SpectrumFftSize::Pts4096: return 4096U;
        case SpectrumFftSize::Pts16384: return 16384U;
    }
    return 1024U;
}
SpectrumAvgMode ScopeModel::spectrumAvgMode() const { return settings_.spectrumAvgMode; }
double ScopeModel::spectrumRbwHz() const
{
    std::size_t n = spectrumFftPointCount();
    double fs = static_cast<double>(n) / std::max(1e-12, secondsPerDivision() * 10.0);
    if(externalCaptureActive_ && selectedChannel_ < externalCapture_.channelCount) {
        const auto& cap = externalCapture_.channels[selectedChannel_];
        if(cap.samples != nullptr && cap.sampleCount >= 64U && cap.sampleRateHz > 0.0) {
            while(n > cap.sampleCount && n > 64U) n >>= 1;
            fs = cap.sampleRateHz;
        }
    }
    return spectrumWindowEnbwBins(settings_.spectrumWindow, n) * (fs / static_cast<double>(n));
}
std::uint64_t ScopeModel::historyIndex() const { return currentTrace().index; }
MeasurementValues ScopeModel::measurements() const { return measurements(selectedChannel_); }
bool ScopeModel::measurementEnabled(std::size_t index) const
{
    return index < settings_.measurementEnabled.size() && settings_.measurementEnabled[index];
}
AcquisitionMode ScopeModel::acquisitionMode() const { return settings_.acquisitionMode; }
MemoryDepth ScopeModel::memoryDepth() const { return settings_.memoryDepth; }
std::size_t ScopeModel::targetRecordLength() const
{
    switch(settings_.memoryDepth) {
        case MemoryDepth::Pts4k: return 4096U;
        case MemoryDepth::Pts64k: return 65536U;
        case MemoryDepth::Pts1M: return 1048576U;
        case MemoryDepth::Pts10M: return 10000000U;
        case MemoryDepth::Auto: {
            const double screenSpan = 10.0 * secondsPerDivision();
            if(screenSpan <= 16.0e-6) return 4096U;
            if(screenSpan <= 260.0e-6) return 65536U;
            if(screenSpan <= 4.0e-3) return 1048576U;
            return 10000000U;
        }
    }
    return 4096U;
}
std::size_t ScopeModel::averageCount() const { return settings_.averageCount; }
TriggerType ScopeModel::triggerType() const { return settings_.triggerType; }
TriggerSlope ScopeModel::triggerSlope() const { return settings_.triggerSlope; }
PulseCondition ScopeModel::pulseCondition() const { return settings_.pulseCondition; }
double ScopeModel::pulseWidthSeconds() const { return settings_.pulseWidthSeconds; }
bool ScopeModel::triggerNoiseReject() const { return settings_.triggerNoiseReject; }
const StaticVector<MeasurementResult, kMeasurementCapacity>& ScopeModel::measurementResults() const
{
    return settings_.measurementResults;
}
bool ScopeModel::cursorTracksWaveform() const { return settings_.cursorTrackWaveform; }
std::size_t ScopeModel::cursorTrackChannel() const { return settings_.cursorTrackChannel; }
bool ScopeModel::mathEnabled() const { return settings_.mathEnabled; }
MathOperation ScopeModel::mathOperation() const { return settings_.mathOperation; }
std::size_t ScopeModel::mathSourceA() const { return settings_.mathSourceA; }
std::size_t ScopeModel::mathSourceB() const { return settings_.mathSourceB; }
double ScopeModel::zoomSecondsPerDivision() const
{
    return settings_.zoom.secondsPerDivision > 0.0 ? settings_.zoom.secondsPerDivision :
        kSecondsPerDivision[static_cast<std::size_t>(settings_.zoomTimebaseIndex)];
}
double ScopeModel::zoomScreenTime(double fraction) const
{
    const double mainWindowStart = screenTime(settings_.zoom.centerFraction - settings_.zoom.widthFraction * 0.5);
    return mainWindowStart + fraction * kHorizontalDivisions * zoomSecondsPerDivision();
}
const DisplaySettingsState& ScopeModel::displaySettings() const { return settings_.display; }
const StaticVector<DiagramSetState, kDiagramSetCapacity>& ScopeModel::diagramSets() const
{
    return settings_.diagramSets;
}
std::size_t ScopeModel::activeDiagramSet() const { return settings_.activeDiagramSet; }
bool ScopeModel::menuOpen() const { return menuOpen_; }
const ZoomState& ScopeModel::zoomState() const { return settings_.zoom; }

double ScopeModel::screenTime(double fraction) const
{
    return ((fraction * kHorizontalDivisions - kHorizontalDivisions / 2) +
            horizontalPositionDivisions()) * secondsPerDivision() + triggerDelaySeconds() + busPanSeconds_;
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
                const double dt = std::max(1e-12, secondsPerDivision() * 10.0 / 1024.0);
                const double vPlus = sampleAnalogVoltage(mathSourceA(), t + dt);
                const double vMinus = sampleAnalogVoltage(mathSourceA(), t - dt);
                return std::clamp((vPlus - vMinus) / (2.0 * dt), -1e12, 1e12);
            }
            case MathOperation::Integrate: {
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
                const double t0 = screenTime(0.0);
                const double span = screenTime(1.0) - t0;
                if(!(span > 0.0)) return 0.0;
                if(!cache.valid || cache.owner != this || cache.source != mathSourceA() ||
                   cache.waveRev != waveformRevision_ || cache.modelRev != revision_ ||
                   cache.t0 != t0 || cache.span != span) {
                    const double dt = span / static_cast<double>(kIntPoints - 1U);
                    double mean = 0.0;
                    for(std::size_t i = 0; i < kIntPoints; ++i) {
                        cache.raw[i] = sampleAnalogVoltage(mathSourceA(), t0 + static_cast<double>(i) * dt);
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
                    cache.source = mathSourceA();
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
        const double sampleInterval = secondsPerDivision() / kSimulationSamplesPerDivision;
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
        const bool rollCyclic = (secondsPerDivision() >= 100e-3 || externalCapture_.rollSampleOffset != 0U);
        if(rollCyclic) {
            const double countD = static_cast<double>(capture.sampleCount);
            position = std::fmod(position, countD);
            if(position < 0.0) position += countD;
        } else if(position < 0.0 || position > static_cast<double>(capture.sampleCount - 1)) {
            return 0.0;
        }
        const auto firstRaw = static_cast<std::size_t>(position) % capture.sampleCount;
        const std::size_t rollOff = externalCapture_.rollSampleOffset % capture.sampleCount;
        auto rolledSample = [&](std::size_t idx) -> std::int16_t {
            return capture.samples[(idx + rollOff) % capture.sampleCount];
        };
        const double fraction = position - std::floor(position);
        double code = 0.0;
        /* Fast timebases (<= 50 ns/div): 8-tap Lanczos-4 sinc(x) reconstruction eliminates
           piecewise-linear corner distortion when few ADC samples span the screen. */
        if(secondsPerDivision() <= 50e-9 && fraction > 1e-6 && fraction < 1.0 - 1e-6 &&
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
        const double acShift = channel.coupling == Coupling::AC ? externalCaptureMeanVolts_[ch] : 0.0;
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

double ScopeModel::displayDivisions(std::size_t ch, double volts) const
{
    constexpr std::array<double, 4> kProbeScales{1.0, 10.0, 100.0, 1000.0};
    if(ch == kChannelCount && mathEnabled()) {
        if(mathOperation() == MathOperation::Fft) {
            return volts / 10.0;
        }
        const double scaleA = channels()[mathSourceA()].voltsPerDivision *
            kProbeScales[static_cast<std::size_t>(std::clamp(channels()[mathSourceA()].probeRatioIndex, 0, 3))];
        const double scaleB = channels()[mathSourceB()].voltsPerDivision *
            kProbeScales[static_cast<std::size_t>(std::clamp(channels()[mathSourceB()].probeRatioIndex, 0, 3))];
        switch(mathOperation()) {
            case MathOperation::Multiply: return volts / std::max(scaleA * scaleB, 1e-12);
            case MathOperation::Divide: return volts; // 1.0 / div
            case MathOperation::Sqrt: return volts / std::max(std::sqrt(std::max(scaleA, 1e-6)), 1e-4);
            case MathOperation::Differentiate: {
                const double vPerSecDiv = (4.0 * scaleA) / std::max(secondsPerDivision(), 1e-12);
                return volts / std::max(vPerSecDiv, 1e-12);
            }
            case MathOperation::Integrate: {
                const double vSecDiv = scaleA * std::max(secondsPerDivision(), 1e-12);
                return volts / std::max(vSecDiv, 1e-18);
            }
            default:
                return volts / std::max(scaleA, scaleB);
        }
    }
    if(ch >= kChannelCount) {
        return 0.0;
    }
    const auto& channel = channels()[ch];
    const double probe = kProbeScales[static_cast<std::size_t>(std::clamp(channel.probeRatioIndex, 0, 3))];
    const double sign = channel.invert ? -1.0 : 1.0;
    return (volts + channel.offsetVolts * probe) / (channel.voltsPerDivision * probe) * sign + channel.offsetDivisions;
}

FixedString<63> ScopeModel::verticalTickLabel(std::size_t ch, int divisionsFromCenter) const
{
    constexpr std::array<double, 4> kProbeScales{1.0, 10.0, 100.0, 1000.0};
    if(ch == kChannelCount && mathEnabled()) {
        FixedString<63> label;
        const double scaleA = channels()[mathSourceA()].voltsPerDivision *
            kProbeScales[static_cast<std::size_t>(std::clamp(channels()[mathSourceA()].probeRatioIndex, 0, 3))];
        const double scaleB = channels()[mathSourceB()].voltsPerDivision *
            kProbeScales[static_cast<std::size_t>(std::clamp(channels()[mathSourceB()].probeRatioIndex, 0, 3))];
        if(mathOperation() == MathOperation::Fft) {
            label.format("%d dBV", divisionsFromCenter * 10);
        } else if(mathOperation() == MathOperation::Multiply) {
            const double v2 = static_cast<double>(divisionsFromCenter) * std::max(scaleA * scaleB, 1e-12);
            label.format("%.3g V^2", v2);
        } else if(mathOperation() == MathOperation::Divide) {
            label.format("%d", divisionsFromCenter);
        } else if(mathOperation() == MathOperation::Differentiate) {
            const double vPerSec = static_cast<double>(divisionsFromCenter) * (4.0 * scaleA) /
                                   std::max(secondsPerDivision(), 1e-12);
            if(std::fabs(vPerSec) >= 1e6) label.format("%.2g MV/s", vPerSec / 1e6);
            else if(std::fabs(vPerSec) >= 1e3) label.format("%.2g kV/s", vPerSec / 1e3);
            else label.format("%.2g V/s", vPerSec);
        } else if(mathOperation() == MathOperation::Integrate) {
            const double vSec = static_cast<double>(divisionsFromCenter) * scaleA * secondsPerDivision();
            if(std::fabs(vSec) >= 1e-3) label.format("%.2g mVs", vSec * 1e3);
            else if(std::fabs(vSec) >= 1e-6) label.format("%.2g uVs", vSec * 1e6);
            else label.format("%.2g nVs", vSec * 1e9);
        } else {
            const double divScale = mathOperation() == MathOperation::Sqrt
                ? std::max(std::sqrt(std::max(scaleA, 1e-6)), 1e-4)
                : std::max(scaleA, scaleB);
            label = format::voltage(static_cast<double>(divisionsFromCenter) * divScale);
        }
        return label;
    }
    if(ch >= kChannelCount) {
        return {};
    }
    const auto& channel = channels()[ch];
    const double probe = kProbeScales[static_cast<std::size_t>(std::clamp(channel.probeRatioIndex, 0, 3))];
    const double sign = channel.invert ? -1.0 : 1.0;
    return format::voltage((divisionsFromCenter - channel.offsetDivisions) *
                           channel.voltsPerDivision * probe * sign - channel.offsetVolts * probe);
}

FixedString<63> ScopeModel::horizontalTickLabel(int tick) const
{
    return format::time(screenTime(static_cast<double>(tick) / kHorizontalDivisions));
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

void ScopeModel::changeHistory(int steps)
{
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
        if(channel.coupling == Coupling::AC) {
            applyAcCoupling(m);
        }
        if(m.frequencyHz <= 0.0 && capture.measurements.frequencyHz > 0.0) {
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

} // namespace

MeasurementValues ScopeModel::measurements(std::size_t ch) const
{
    if(ch == kChannelCount) {
        if(!mathEnabled() || mathOperation() == MathOperation::Fft) {
            return {};
        }
        constexpr std::size_t kMathSamples = 512;
        const double t0 = screenTime(0.0);
        const double dt = (screenTime(1.0) - t0) / static_cast<double>(kMathSamples - 1);
        const auto m = analyzeSampledSeries(kMathSamples, dt, [&](std::size_t i) {
            return sampleVoltage(kChannelCount, t0 + static_cast<double>(i) * dt);
        });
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
        constexpr std::size_t kMathSamples = 512;
        const double t0 = screenTime(0.0);
        const double dt = (screenTime(1.0) - t0) / static_cast<double>(kMathSamples - 1);
        const auto m = analyzeSampledSeries(kMathSamples, dt, [&](std::size_t i) {
            return sampleVoltage(kChannelCount, t0 + static_cast<double>(i) * dt);
        });
        return pickFromMetrics(m);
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

void ScopeModel::buildCachedStatusHeader() const
{
    auto& state = statusHeaderCache_;
    state.triggerChannel = triggerSource();
    switch(triggerType()) {
        case TriggerType::Edge: state.triggerType = "Edge"; break;
        case TriggerType::PulseWidth: state.triggerType = "Pulse width"; break;
        case TriggerType::Runt: state.triggerType = "Runt"; break;
        case TriggerType::Window: state.triggerType = "Window"; break;
        case TriggerType::SlewRate: state.triggerType = "Slew rate"; break;
    }
    state.triggerLevel = format::voltage(triggerLevelVolts());
    state.triggerMode = modeName(captureMode());
    if(rollModeActive()) {
        state.triggerState = "Roll";
    } else {
        switch(triggerState_) {
            case TriggerState::Stop: state.triggerState = "Stop"; break;
            case TriggerState::Triggered: state.triggerState = "Trig'd"; break;
            case TriggerState::Ready: state.triggerState = "Ready"; break;
            case TriggerState::Auto: state.triggerState = "Auto"; break;
        }
    }
    state.triggerRising = triggerRisingEdge();
    state.triggerSlope = triggerSlope() == TriggerSlope::Rising ? "Rising" :
        (triggerSlope() == TriggerSlope::Falling ? "Falling" : "Both");
    state.timePerDiv = format::time(secondsPerDivision());
    state.timePerDiv.append("/");
    state.horizontalPos = format::time(screenTime(0.5));
    if(settings_.memoryDepth == MemoryDepth::Auto) {
        state.sampleRate = format::sampleRate(kSimulationSamplesPerDivision / secondsPerDivision());
        state.recordLength = format::recordLength(kSimulationRecordLength);
    }
    else {
        const double pts = static_cast<double>(targetRecordLength());
        const double simRate = std::min(12.5e9, pts / (10.0 * secondsPerDivision()));
        state.sampleRate = format::sampleRate(simRate);
        const double dispPts = (targetRecordLength() == 4096U) ? 4000.0 :
                               (targetRecordLength() == 65536U ? 64000.0 :
                               (targetRecordLength() == 1048576U ? 1000000.0 : pts));
        state.recordLength = format::recordLength(dispPts);
    }
    if(externalCaptureActive_ && externalCapture_.channelCount != 0U) {
        const auto& capture = externalCapture_.channels[0];
        const double aggregateRate = capture.sampleRateHz *
                                     static_cast<double>(externalCapture_.channelCount);
        if(externalCapture_.channelCount > 1U && capture.sampleRateHz >= 10.0e6) {
            state.sampleRate.format("%.2f GS/s / %.0f MS/s",
                aggregateRate / 1.0e9, capture.sampleRateHz / 1.0e6);
        }
        else {
            state.sampleRate = format::sampleRate(capture.sampleRateHz);
        }
        const double nominalPts = (capture.sampleCount == 4096U) ? 4000.0 :
                                  (capture.sampleCount == 65536U ? 64000.0 :
                                  (capture.sampleCount == 1048576U ? 1000000.0 :
                                  static_cast<double>(capture.sampleCount)));
        state.recordLength = format::recordLength(nominalPts);
    }
    switch(acquisitionMode()) {
        case AcquisitionMode::Sample: state.acquisitionMode = "Sample"; break;
        case AcquisitionMode::PeakDetect: state.acquisitionMode = "Peak Detect"; break;
        case AcquisitionMode::HighRes: state.acquisitionMode = "High Res"; break;
        case AcquisitionMode::Average:
            state.acquisitionMode.format("Average %u", static_cast<unsigned>(averageCount()));
            break;
        case AcquisitionMode::Envelope: state.acquisitionMode = "Envelope"; break;
    }
    state.history.format("Hist %llu", static_cast<unsigned long long>(historyIndex()));
    state.notificationCount = static_cast<int>(std::min<std::size_t>(unreadNotificationCount_, 99));
    state.notificationSeverity = NotificationSeverity::Info;
    for(const auto& item : notifications_) {
        if(!item.unread) continue;
        if(item.severity == NotificationSeverity::Error ||
           (item.severity == NotificationSeverity::Warning &&
            state.notificationSeverity == NotificationSeverity::Info)) {
            state.notificationSeverity = item.severity;
        }
    }
}

void ScopeModel::refreshCachedState() const
{
    if(cachedRevision_ == revision_) {
        if(cachedWaveformRevision_ != waveformRevision_) {
            buildCachedStatusHeader();
            buildCachedResultTable();
            if(menuOpen_ && page_ == MenuPage::Measurement) {
                dialogCache_ = buildDialog(nullptr);
            }
            cachedWaveformRevision_ = waveformRevision_;
        }
        return;
    }
    buildCachedStatusHeader();
    signalCardsCache_.clear();
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        const auto& channel = channels()[ch];
        SignalCardState card;
        card.name = channelLabel(ch);
        card.enabled = channel.enabled;
        card.selected = ch == selectedChannel_;
        card.scale = format::voltage(channel.voltsPerDivision * probeRatioScale(channel.probeRatioIndex));
        card.scale.append("/");
        if(std::abs(channel.offsetVolts) < 1e-12 && std::abs(channel.offsetDivisions) >= 1e-4) {
            card.offset.format("Pos %+.2f div", channel.offsetDivisions);
        }
        else {
            card.offset = format::voltage(channel.offsetVolts * probeRatioScale(channel.probeRatioIndex));
        }
        card.bandwidth = bandwidthLabel(channel.bandwidthLimit ? channel.bandwidth : Bandwidth::Full);
        card.coupling = couplingLabel(channel.coupling);
        card.coupling.append(channel.terminatedAtFiftyOhms ? u8" 50 \u03A9" : u8" 1 M\u03A9");
        signalCardsCache_.push_back(card);
    }
    if(mathEnabled()) {
        SignalCardState mathCard;
        mathCard.name = "M1";
        mathCard.enabled = true;
        mathCard.selected = false;
        if(mathOperation() == MathOperation::Fft) {
            mathCard.scale = "10 dB/";
            mathCard.offset = "0 dBV";
        }
        else if(mathOperation() == MathOperation::Multiply) {
            const double scaleA = channels()[mathSourceA()].voltsPerDivision *
                                  probeRatioScale(channels()[mathSourceA()].probeRatioIndex);
            const double scaleB = channels()[mathSourceB()].voltsPerDivision *
                                  probeRatioScale(channels()[mathSourceB()].probeRatioIndex);
            const double v2 = std::max(scaleA * scaleB, 1e-12);
            mathCard.scale.format("%.3g V^2/", v2);
            mathCard.offset = "0 V^2";
        }
        else if(mathOperation() == MathOperation::Divide) {
            mathCard.scale = "1 /div";
            mathCard.offset = "0";
        }
        else {
            const double scaleA = channels()[mathSourceA()].voltsPerDivision *
                                  probeRatioScale(channels()[mathSourceA()].probeRatioIndex);
            const double scaleB = channels()[mathSourceB()].voltsPerDivision *
                                  probeRatioScale(channels()[mathSourceB()].probeRatioIndex);
            mathCard.scale = format::voltage(std::max(scaleA, scaleB));
            mathCard.scale.append("/");
            mathCard.offset = "0 V";
        }
        mathCard.bandwidth = "Math";
        mathCard.coupling = "Math";
        signalCardsCache_.push_back(mathCard);
    }
    activatorsCache_.clear();
    activatorsCache_.push_back({"Math", true, mathEnabled()});
    activatorsCache_.push_back({"Ref", true, refEnabled()});
    activatorsCache_.push_back({"Spec", true, spectrumEnabled()});
    dialogCache_ = buildDialog(nullptr);
    navItemsCache_.clear();
    for(const auto& entry : kPages) {
        NavItemState item;
        item.label = entry.second;
        item.page = static_cast<int>(entry.first);
        item.selected = page_ == entry.first;
        item.enabled = entry.first != MenuPage::Math || mathEnabled();
        navItemsCache_.push_back(item);
    }
    buildCachedResultTable();
    buildCachedSaveRecallSlots();
    cachedRevision_ = revision_;
    cachedWaveformRevision_ = waveformRevision_;
}

void ScopeModel::buildCachedSaveRecallSlots() const
{
    for(std::size_t slotIndex = 0; slotIndex < kVisibleSettingsSlotCount; ++slotIndex) {
        auto& state = saveRecallSlotsCache_[slotIndex];
        state = {};
        if(!savedSetups_[slotIndex]) continue;
        state.saved = true;
        const Settings& saved = *savedSetups_[slotIndex];
        bool first = true;
        for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
            if(saved.channels[ch].enabled) {
                if(!first) state.summary.append(" ");
                state.summary.append(channelLabel(ch));
                first = false;
            }
        }
        if(first) state.summary.append("No active channels");
        state.summary.append(" | ");
        state.summary.append(format::time(kSecondsPerDivision[static_cast<std::size_t>(saved.timebaseIndex)]));
        state.summary.append("/div");
    }
}

const StatusHeaderState& ScopeModel::statusHeader() const
{
    refreshCachedState();
    if(fixedClockEnabled_) {
        char buffer[16]{};
        std::snprintf(buffer, sizeof buffer, "%04d-%02d-%02d", fixedYear_, fixedMonth_, fixedDay_);
        statusHeaderCache_.date = buffer;
        const auto hour = static_cast<unsigned>(fixedSecondsOfDay_ / 3600U);
        const auto minute = static_cast<unsigned>((fixedSecondsOfDay_ / 60U) % 60U);
        const auto second = static_cast<unsigned>(fixedSecondsOfDay_ % 60U);
        std::snprintf(buffer, sizeof buffer, "%02u:%02u:%02u", hour, minute, second);
        statusHeaderCache_.time = buffer;
        return statusHeaderCache_;
    }
    const std::time_t now = std::time(nullptr);
    if(const auto* local = std::localtime(&now)) {
        char buffer[16]{};
        std::strftime(buffer, sizeof buffer, "%Y-%m-%d", local);
        statusHeaderCache_.date = buffer;
        std::strftime(buffer, sizeof buffer, "%H:%M:%S", local);
        statusHeaderCache_.time = buffer;
    }
    return statusHeaderCache_;
}

void ScopeModel::setFixedClock(int year, int month, int day, int hour, int minute, int second)
{
    fixedYear_ = year;
    fixedMonth_ = month;
    fixedDay_ = day;
    fixedSecondsOfDay_ = static_cast<std::uint32_t>(hour * 3600 + minute * 60 + second);
    fixedClockEnabled_ = true;
    ++statusHeaderRevision_;
}

void ScopeModel::advanceFixedClockSeconds(std::uint32_t seconds)
{
    if(!fixedClockEnabled_ || seconds == 0U) {
        return;
    }
    std::uint64_t remaining = static_cast<std::uint64_t>(fixedSecondsOfDay_) + seconds;
    while(remaining >= 86400U) {
        remaining -= 86400U;
        const bool leapYear = fixedYear_ % 4 == 0 &&
            (fixedYear_ % 100 != 0 || fixedYear_ % 400 == 0);
        constexpr int daysPerMonth[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        const int monthLength = fixedMonth_ == 2 && leapYear ? 29 : daysPerMonth[fixedMonth_ - 1];
        if(++fixedDay_ > monthLength) {
            fixedDay_ = 1;
            if(++fixedMonth_ > 12) {
                fixedMonth_ = 1;
                ++fixedYear_;
            }
        }
    }
    fixedSecondsOfDay_ = static_cast<std::uint32_t>(remaining);
    ++statusHeaderRevision_;
}

void ScopeModel::clearFixedClock()
{
    if(fixedClockEnabled_) {
        fixedClockEnabled_ = false;
        ++statusHeaderRevision_;
    }
}

bool ScopeModel::setChannelVoltsPerDivision(std::size_t channel, double voltsPerDivision)
{
    if(channel >= kChannelCount || !std::isfinite(voltsPerDivision)) {
        return false;
    }
    for(std::size_t index = 0; index < kVoltsPerDivision.size(); ++index) {
        if(kVoltsPerDivision[index] == voltsPerDivision) {
            settings_.channels[channel].voltsPerDivision = voltsPerDivision;
            settings_.channels[channel].scaleIndex = static_cast<int>(index);
            markRevisionChanged();
            return true;
        }
    }
    return false;
}

bool ScopeModel::setTimebaseSecondsPerDivision(double secondsPerDivision)
{
    if(!std::isfinite(secondsPerDivision)) {
        return false;
    }
    for(std::size_t index = 0; index < kSecondsPerDivision.size(); ++index) {
        if(kSecondsPerDivision[index] == secondsPerDivision) {
            settings_.timebaseIndex = static_cast<int>(index);
            settings_.horizontalPosition = 0.0;
            settings_.zoom.secondsPerDivision = settings_.zoom.widthFraction * secondsPerDivision;
            settings_.zoomTimebaseIndex = nearestTimebaseIndex(settings_.zoom.secondsPerDivision);
            markRevisionChanged();
            return true;
        }
    }
    return false;
}

const StaticVector<NotificationItem, kNotificationCapacity>& ScopeModel::notifications() const
{
    return notifications_;
}

std::size_t ScopeModel::unreadNotificationCount() const
{
    return unreadNotificationCount_;
}

const ToastState& ScopeModel::toastState() const
{
    return toastState_;
}

const std::array<SaveRecallSlotState, kVisibleSettingsSlotCount>& ScopeModel::saveRecallSlots() const
{
    refreshCachedState();
    return saveRecallSlotsCache_;
}

void ScopeModel::markNotificationsRead()
{
    if(unreadNotificationCount_ == 0) return;
    for(auto& item : notifications_) item.unread = false;
    unreadNotificationCount_ = 0;
    markRevisionChanged();
}

void ScopeModel::clearNotifications()
{
    if(notifications_.empty()) return;
    notifications_.clear();
    unreadNotificationCount_ = 0;
    markRevisionChanged();
}

void ScopeModel::addNotification(NotificationSeverity severity, std::string_view text, bool showToast)
{
    if(notifications_.full()) {
        if(notifications_.front().unread && unreadNotificationCount_ > 0) --unreadNotificationCount_;
        notifications_.erase(std::size_t{0});
    }
    NotificationItem item;
    item.severity = severity;
    item.timestampSeconds = elapsedSeconds_;
    item.text = text;
    notifications_.push_back(item);
    ++unreadNotificationCount_;
    if(showToast) {
        toastState_.text = text;
        toastState_.remainingSeconds = 2.0;
        toastState_.visible = true;
    }
    markRevisionChanged();
}

Text8 ScopeModel::channelLabel(std::size_t ch)
{
    Text8 label;
    label.format("C%u", static_cast<unsigned>(ch + 1));
    return label;
}

std::string_view ScopeModel::couplingLabel(Coupling coupling)
{
    switch(coupling) {
        case Coupling::DC: return "DC";
        case Coupling::AC: return "AC";
        case Coupling::GND: return "GND";
    }
    return {};
}

std::string_view ScopeModel::bandwidthLabel(Bandwidth bandwidth)
{
    switch(bandwidth) {
        case Bandwidth::Full: return "Full";
        case Bandwidth::Limit20MHz: return kSimulationBandwidth20MHz;
        case Bandwidth::Limit200MHz: return kSimulationBandwidth200MHz;
    }
    return {};
}

const StaticVector<SignalCardState, kTraceCount>& ScopeModel::signalCards() const
{
    refreshCachedState();
    return signalCardsCache_;
}

const StaticVector<ActivatorState, kActivatorCapacity>& ScopeModel::activators() const
{
    refreshCachedState();
    return activatorsCache_;
}

const DialogState& ScopeModel::dialog() const
{
    refreshCachedState();
    return dialogCache_;
}

const StaticVector<NavItemState, kNavItemCapacity>& ScopeModel::navItems() const
{
    refreshCachedState();
    return navItemsCache_;
}

void ScopeModel::buildCachedResultTable() const
{
    auto& state = resultTableCache_;
    state = {};
    const bool measure = hasAnalysis(AnalysisKind::Measurement);
    const bool cursors = cursorsEnabled();
    const bool configuredMeasurements = !settings_.measurementResults.empty();
    state.visible = measure || cursors || configuredMeasurements;
    if(measure) {
        state.title = "Measurement";
        for(const auto& object : settings_.analysis) {
            if(object.kind != AnalysisKind::Measurement) {
                continue;
            }
            const Text8 prefix = channelLabel(object.index);
            const auto values = measurements(object.index);
            if(measurementEnabled(0)) {
                ResultCell cell;
                cell.first = prefix;
                cell.first.append(" f");
                cell.second = format::frequency(values.frequencyHz);
                state.cells.push_back(cell);
            }
            if(measurementEnabled(1)) {
                ResultCell cell;
                cell.first = prefix;
                cell.first.append(" Vpp");
                cell.second = format::voltage(values.peakToPeakVolts);
                state.cells.push_back(cell);
            }
            if(measurementEnabled(2)) {
                ResultCell cell;
                cell.first = prefix;
                cell.first.append(" RMS");
                cell.second = format::voltage(values.rmsVolts);
                state.cells.push_back(cell);
            }
            if(measurementEnabled(3)) {
                ResultCell cell;
                cell.first = prefix;
                cell.first.append(" Mean");
                cell.second = format::voltage(values.meanVolts);
                state.cells.push_back(cell);
            }
        }
    }
    else if(configuredMeasurements) {
        state.title = "Measurement";
    }
    for(const auto& result : settings_.measurementResults) {
        Text24 prefix;
        if(result.source < kChannelCount) {
            prefix = channelLabel(result.source);
        }
        else {
            prefix = "M1";
        }
        prefix.append(" ");
        const auto name = measurementTypeName(result.type);
        prefix.append(name);
        const auto appendResult = [&](std::string_view field, double value, bool valid) {
            ResultCell cell;
            cell.first = prefix;
            cell.first.append(" ");
            cell.first.append(field);
            cell.second = valid ? formatMeasurementValue(result.type, value) : FixedString<63>("Invalid");
            state.cells.push_back(cell);
        };
        appendResult("current", result.current, result.valid);
        appendResult("mean", result.mean, result.valid && result.count > 0);
        appendResult("min", result.minimum, result.valid && result.count > 0);
        appendResult("max", result.maximum, result.valid && result.count > 0);
        appendResult("stddev", result.standardDeviation, result.valid && result.count > 1);
        ResultCell count;
        count.first = prefix;
        count.first.append(" count");
        count.second.format("%llu", static_cast<unsigned long long>(result.count));
        state.cells.push_back(count);
    }
    if(cursors) {
        state.title = (measure || configuredMeasurements) ? "Measurement / Cursor" : "Cursor";
        const double x1 = screenTime(cursorOneFraction());
        const double x2 = screenTime(cursorTwoFraction());
        ResultCell xOne{"X1", format::time(x1)};
        ResultCell xTwo{"X2", format::time(x2)};
        ResultCell delta{u8"\u0394x", format::time(cursorDeltaSeconds())};
        state.cells.push_back(xOne);
        state.cells.push_back(xTwo);
        state.cells.push_back(delta);
        ResultCell inverse;
        inverse.first = "1/Δx";
        inverse.second = cursorDeltaSeconds() != 0.0 ?
            format::frequency(1.0 / std::abs(cursorDeltaSeconds())) : FixedString<63>("Invalid");
        ResultCell yOne{"Y1", format::voltage(cursorYVolts(0))};
        ResultCell yTwo{"Y2", format::voltage(cursorYVolts(1))};
        ResultCell yDelta{"\u0394y", format::voltage(cursorYVolts(1) - cursorYVolts(0))};
        state.cells.push_back(inverse);
        state.cells.push_back(yOne);
        state.cells.push_back(yTwo);
        state.cells.push_back(yDelta);
    }
}

const ResultTableState& ScopeModel::resultTable() const
{
    refreshCachedState();
    return resultTableCache_;
}

bool ScopeModel::resultTableVisible() const
{
    return hasAnalysis(AnalysisKind::Measurement) || cursorsEnabled() ||
           !settings_.measurementResults.empty();
}

bool ScopeModel::fftMagnitudes(double* bins, std::size_t capacity, SpectrumAxis& axis) const
{
    return calculateFft(*this, bins, capacity, axis);
}

double ScopeModel::cursorDeltaSeconds() const
{
    return (cursorTwoFraction() - cursorOneFraction()) * kHorizontalDivisions * secondsPerDivision();
}

ToolbarItemState ScopeModel::toolbarState(ToolbarCommand command) const
{
    switch(command) {
        case ToolbarCommand::Undo: return {!undo_.empty(), false};
        case ToolbarCommand::Redo: return {!redo_.empty(), false};
        case ToolbarCommand::Measure:
            return {true, hasAnalysis(AnalysisKind::Measurement) || !settings_.measurementResults.empty()};
        case ToolbarCommand::Zoom: return {true, settings_.zoom.active};
        case ToolbarCommand::Annotate: return {false, false};
        case ToolbarCommand::AddSpectrum: return {true, spectrumEnabled()};
        case ToolbarCommand::Delete:
            return {!settings_.analysis.empty() || !settings_.measurementResults.empty(), false};
        case ToolbarCommand::AddCursor: return {true, cursorsEnabled()};
        case ToolbarCommand::RunStop: return {true, isRunning()};
        case ToolbarCommand::Preset: return {true, false};
        case ToolbarCommand::Settings: return {true, menuOpen_ && page_ == MenuPage::Settings};
    }
    return {false, false};
}

void ScopeModel::refreshTriggerState(const Settings& previous)
{
    if(previous.captureMode != captureMode() || previous.running != isRunning() ||
       previous.triggerSource != triggerSource() || previous.triggerLevel != triggerLevelVolts() ||
       previous.triggerRising != triggerRisingEdge() || previous.triggerHoldoff != settings_.triggerHoldoff ||
       previous.triggerType != settings_.triggerType || previous.triggerSlope != settings_.triggerSlope ||
       previous.pulseCondition != settings_.pulseCondition || previous.pulseWidthSeconds != settings_.pulseWidthSeconds ||
       previous.triggerNoiseReject != settings_.triggerNoiseReject ||
       previous.channels[triggerSource()].coupling != channels()[triggerSource()].coupling ||
       previous.channels[triggerSource()].skewSeconds != channels()[triggerSource()].skewSeconds) {
        updateTriggerState();
    }
}

void ScopeModel::commit(Settings previous)
{
    if(previous == settings_) {
        return;
    }
    lastEditGroup_ = EditGroup::None;
    lastEditTarget_ = -1;
    if(!(previous.bus == settings_.bus)) resetBus();
    refreshTriggerState(previous);
    if(undo_.full()) {
        undo_.erase(std::size_t{0});
    }
    undo_.push_back(std::move(previous));
    redo_.clear();
    markRevisionChanged();
}

void ScopeModel::commitContinuous(EditGroup group, int target, Settings previous)
{
    if(previous == settings_) {
        return;
    }
    if(group != EditGroup::None && lastEditGroup_ == group && lastEditTarget_ == target && !undo_.empty()) {
        refreshTriggerState(previous);
        redo_.clear();
        markRevisionChanged();
        return;
    }
    refreshTriggerState(previous);
    if(undo_.full()) {
        undo_.erase(std::size_t{0});
    }
    undo_.push_back(std::move(previous));
    redo_.clear();
    lastEditGroup_ = group;
    lastEditTarget_ = target;
    markRevisionChanged();
}

void ScopeModel::setStorageSavePolicy(StorageSavePolicy policy)
{
    if(policy > StorageSavePolicy::SdOnly || policy == storageSavePolicy_) {
        return;
    }
    storageSavePolicy_ = policy;
    markRevisionChanged();
    if(storageHandler_ != nullptr) {
        storageHandler_(StorageUiAction::PolicyChanged, nullptr, storageHandlerCtx_);
    }
}

void ScopeModel::setStorageActionHandler(StorageActionHandler handler, void* ctx)
{
    storageHandler_ = handler;
    storageHandlerCtx_ = ctx;
}

void ScopeModel::setStorageSnapshot(const StorageFileItem* items, std::size_t count,
                                    bool sdOnline, std::string_view statusText)
{
    storageFileCount_ = std::min(count, kStorageFileListCapacity);
    for(std::size_t i = 0; i < storageFileCount_; ++i) {
        storageFiles_[i] = items != nullptr ? items[i] : StorageFileItem{};
    }
    if(storageFileCount_ == 0) {
        storageSelectedIndex_ = 0;
    } else if(storageSelectedIndex_ >= storageFileCount_) {
        storageSelectedIndex_ = storageFileCount_ - 1U;
    }
    storageSdOnline_ = sdOnline;
    if(!statusText.empty()) {
        storageStatus_ = statusText;
    }
    markRevisionChanged();
}

void ScopeModel::requestStorageAction(StorageUiAction action, const char* arg)
{
    if(storageHandler_ != nullptr) {
        storageHandler_(action, arg, storageHandlerCtx_);
        return;
    }
    showInfoToast("Storage backend offline");
}

void ScopeModel::markRevisionChanged()
{
    ++revision_;
}

void ScopeModel::restore(StaticVector<Settings, kUndoCapacity>& from,
                         StaticVector<Settings, kUndoCapacity>& to)
{
    if(from.empty()) {
        return;
    }
    lastEditGroup_ = EditGroup::None;
    lastEditTarget_ = -1;
    if(to.full()) {
        to.erase(std::size_t{0});
    }
    to.push_back(std::move(settings_));
    settings_ = std::move(from.back());
    from.pop_back();
    if(!(to.back().bus == settings_.bus)) resetBus();
    refreshTriggerState(to.back());
    markRevisionChanged();
}

void ScopeModel::setTriggerLevelVolts(double volts)
{
    if(std::isfinite(volts)) {
        auto previous = settings_;
        const auto& src = channels()[triggerSource()];
        const double probe = probeRatioScale(src.probeRatioIndex);
        const double limit = std::max(2.0 * probe, src.voltsPerDivision * probe * 5.0);
        settings_.triggerLevel = std::clamp(volts, -limit, limit);
        commitContinuous(EditGroup::TriggerLevel, static_cast<int>(triggerSource()), std::move(previous));
    }
}

void ScopeModel::setTriggerSource(std::size_t channel)
{
    if(channel < kChannelCount && settings_.triggerSource != channel) {
        auto previous = settings_;
        settings_.triggerSource = channel;
        commit(std::move(previous));
    }
}

void ScopeModel::setHorizontalPositionDivisions(double divisions)
{
    if(std::isfinite(divisions)) {
        auto previous = settings_;
        settings_.horizontalPosition = std::clamp(divisions, -5.0, 5.0);
        commitContinuous(EditGroup::HorizontalPos, 0, std::move(previous));
    }
}

void ScopeModel::setChannelOffsetDivisions(std::size_t ch, double divisions)
{
    if(ch < kChannelCount && std::isfinite(divisions)) {
        auto previous = settings_;
        settings_.channels[ch].offsetDivisions = std::clamp(divisions, -3.5, 3.5);
        commitContinuous(EditGroup::ChannelOffset, static_cast<int>(ch), std::move(previous));
    }
}

void ScopeModel::setDisplayIntensity(bool grid, int percentage)
{
    auto previous = settings_;
    int& value = grid ? settings_.display.gridIntensity : settings_.display.intensity;
    value = std::clamp(percentage, 0, 100);
    commitContinuous(EditGroup::DisplayIntensity, grid ? 1 : 0, std::move(previous));
}

void ScopeModel::setPersistenceMode(PersistenceMode mode)
{
    auto previous = settings_;
    settings_.display.persistence = mode;
    ++persistenceGeneration_;
    commit(std::move(previous));
}

void ScopeModel::setTraceStyle(TraceStyle style)
{
    auto previous = settings_;
    settings_.display.traceStyle = style;
    ++persistenceGeneration_;
    commit(std::move(previous));
}

void ScopeModel::clearPersistence()
{
    ++persistenceGeneration_;
    ++waveformRevision_;
    addNotification(NotificationSeverity::Info, "Persistence cleared", true);
}

void ScopeModel::setCursorFraction(int which, double fraction)
{
    if((which == 0 || which == 1) && std::isfinite(fraction)) {
        auto previous = settings_;
        settings_.cursorX[which] = std::clamp(fraction, 0.02, 0.98);
        commitContinuous(EditGroup::CursorX, which, std::move(previous));
    }
}

void ScopeModel::setCursorYVolts(int which, double volts)
{
    if((which == 0 || which == 1) && std::isfinite(volts)) {
        auto previous = settings_;
        const auto& ch = channels()[selectedChannel_];
        const double probe = probeRatioScale(ch.probeRatioIndex);
        const double limit = std::max(2.0 * probe, ch.voltsPerDivision * probe * 5.0);
        settings_.cursorY[static_cast<std::size_t>(which)] = std::clamp(volts, -limit, limit);
        commitContinuous(EditGroup::CursorY, which, std::move(previous));
    }
}

void ScopeModel::setTriggerWindowLevels(double lowerVolts, double upperVolts)
{
    if(!std::isfinite(lowerVolts) || !std::isfinite(upperVolts)) return;
    const auto& src = channels()[triggerSource()];
    const double probe = probeRatioScale(src.probeRatioIndex);
    const double limit = std::max(2.0 * probe, src.voltsPerDivision * probe * 5.0);
    double lo = std::clamp(lowerVolts, -limit, limit);
    double hi = std::clamp(upperVolts, -limit, limit);
    if(lo > hi) std::swap(lo, hi);
    auto previous = settings_;
    settings_.triggerLowerLevel = static_cast<float>(lo);
    settings_.triggerUpperLevel = static_cast<float>(hi);
    commit(std::move(previous));
}

void ScopeModel::setXyMode(bool enabled)
{
    if(settings_.xyMode == enabled) return;
    auto previous = settings_;
    settings_.xyMode = enabled;
    commit(std::move(previous));
}

void ScopeModel::captureRefWaveform()
{
    const std::size_t ch = std::min<std::size_t>(selectedChannel_, kChannelCount - 1U);
    const double t0 = screenTime(0.0);
    const double span = screenTime(1.0) - t0;
    if(!(span > 0.0) || !std::isfinite(t0) || !std::isfinite(span)) {
        return;
    }
    const auto& channel = channels()[ch];
    constexpr std::array<double, 4> kProbeScales{1.0, 10.0, 100.0, 1000.0};
    const double probe = kProbeScales[static_cast<std::size_t>(std::clamp(channel.probeRatioIndex, 0, 3))];

    double freqHz = 0.0;
    if(externalCaptureActive_ && ch < externalCapture_.channelCount) {
        freqHz = rawMeasurements(ch).frequencyHz;
    } else {
        freqHz = channel.frequencyHz;
    }
    const double cyclesInSpan = (freqHz > 0.0 && std::isfinite(freqHz)) ? (span * freqHz) : 0.0;
    const bool extValid = externalCaptureActive_ && ch < externalCapture_.channelCount &&
                          externalCapture_.channels[ch].samples != nullptr &&
                          externalCapture_.channels[ch].sampleCount >= 2U &&
                          externalCapture_.channels[ch].sampleRateHz > 0.0;
    const double rawSamplesInSpan = extValid ? (span * externalCapture_.channels[ch].sampleRateHz) : 0.0;
    const bool usePeakMode = extValid
        ? (rawSamplesInSpan > static_cast<double>(kRefSampleCount) &&
           (cyclesInSpan > 32.0 || cyclesInSpan <= 0.0 || rawSamplesInSpan >= 8192.0))
        : (cyclesInSpan > 32.0);

    std::array<double, kRefSampleCount> rawVolts{};
    if(usePeakMode) {
        constexpr std::size_t kPairs = kRefSampleCount / 2U;
        if(extValid && channel.coupling != Coupling::GND) {
            const auto& cap = externalCapture_.channels[ch];
            const double q8ToVolts = cap.voltsPerCode / 256.0;
            const double acShift = (channel.coupling == Coupling::AC) ? externalCaptureMeanVolts_[ch] : 0.0;
            const bool rollCyclic = (secondsPerDivision() >= 100e-3 || externalCapture_.rollSampleOffset != 0U);
            const std::size_t rollOff = externalCapture_.rollSampleOffset % cap.sampleCount;
            const double countD = static_cast<double>(cap.sampleCount);
            auto codeToVolts = [&](std::int16_t code) -> double {
                return (static_cast<double>(code) * q8ToVolts + cap.offsetVolts - acShift) * probe;
            };
            bool hasFullMinMax = false;
            std::int16_t fullLoCode = 32767;
            std::int16_t fullHiCode = -32768;
            auto ensureFullMinMax = [&]() {
                if(hasFullMinMax) return;
                for(std::size_t idx = 0; idx < cap.sampleCount; ++idx) {
                    const std::int16_t c = cap.samples[idx];
                    if(c < fullLoCode) fullLoCode = c;
                    if(c > fullHiCode) fullHiCode = c;
                }
                hasFullMinMax = true;
            };
            for(std::size_t b = 0; b < kPairs; ++b) {
                const double tb0 = t0 + (static_cast<double>(b) / static_cast<double>(kPairs)) * span;
                const double tb1 = t0 + (static_cast<double>(b + 1U) / static_cast<double>(kPairs)) * span;
                const double p0 = (externalCapture_.triggerTimeSeconds + tb0) * cap.sampleRateHz -
                                  static_cast<double>(cap.firstSample);
                const double p1 = (externalCapture_.triggerTimeSeconds + tb1) * cap.sampleRateHz -
                                  static_cast<double>(cap.firstSample);
                if(!std::isfinite(p0) || !std::isfinite(p1)) {
                    rawVolts[b * 2U] = 0.0;
                    rawVolts[b * 2U + 1U] = 0.0;
                    continue;
                }
                if(!rollCyclic && (p1 < 0.0 || p0 > countD - 1.0)) {
                    rawVolts[b * 2U] = 0.0;
                    rawVolts[b * 2U + 1U] = 0.0;
                    continue;
                }
                if(rollCyclic) {
                    const double f0 = std::floor(p0);
                    const double f1 = std::ceil(p1);
                    const double nSampD = std::max(1.0, f1 - f0 + 1.0);
                    if(!std::isfinite(nSampD) || nSampD >= countD) {
                        ensureFullMinMax();
                        rawVolts[b * 2U] = codeToVolts(fullLoCode);
                        rawVolts[b * 2U + 1U] = codeToVolts(fullHiCode);
                    } else {
                        double remD = std::fmod(f0, countD);
                        if(remD < 0.0) remD += countD;
                        const std::size_t rem = std::min<std::size_t>(
                            cap.sampleCount - 1U, static_cast<std::size_t>(remD));
                        const std::size_t nSamp = static_cast<std::size_t>(nSampD);
                        std::size_t idx = (rem + rollOff) % cap.sampleCount;
                        std::int16_t loCode = cap.samples[idx];
                        std::int16_t hiCode = loCode;
                        for(std::size_t k = 1U; k < nSamp; ++k) {
                            if(++idx == cap.sampleCount) idx = 0U;
                            const std::int16_t c = cap.samples[idx];
                            if(c < loCode) loCode = c;
                            if(c > hiCode) hiCode = c;
                        }
                        rawVolts[b * 2U] = codeToVolts(loCode);
                        rawVolts[b * 2U + 1U] = codeToVolts(hiCode);
                    }
                } else {
                    const double c0 = std::clamp(std::floor(p0), 0.0, countD - 1.0);
                    const double c1 = std::clamp(std::ceil(p1), c0, countD - 1.0);
                    const std::size_t i0 = static_cast<std::size_t>(c0);
                    const std::size_t i1 = static_cast<std::size_t>(c1);
                    std::int16_t loCode = cap.samples[i0];
                    std::int16_t hiCode = loCode;
                    for(std::size_t idx = i0 + 1U; idx <= i1; ++idx) {
                        const std::int16_t c = cap.samples[idx];
                        if(c < loCode) loCode = c;
                        if(c > hiCode) hiCode = c;
                    }
                    double loV = codeToVolts(loCode);
                    double hiV = codeToVolts(hiCode);
                    if(p0 < 0.0 || p1 > countD - 1.0) {
                        loV = std::min(loV, 0.0);
                        hiV = std::max(hiV, 0.0);
                    }
                    rawVolts[b * 2U] = loV;
                    rawVolts[b * 2U + 1U] = hiV;
                }
            }
        } else {
            /* Analytical simulator dense envelope: sample endpoints + waveform extrema phases cleanly. */
            const auto& trace = currentTrace();
            const double period = freqHz > 0.0 ? (1.0 / freqHz) : span;
            constexpr std::array<double, 4> kKeyPhases{0.10, 0.25, 0.60, 0.75};
            for(std::size_t b = 0; b < kPairs; ++b) {
                const double tb0 = t0 + (static_cast<double>(b) / static_cast<double>(kPairs)) * span;
                const double tb1 = t0 + (static_cast<double>(b + 1U) / static_cast<double>(kPairs)) * span;
                double loV = sampleVoltage(ch, tb0);
                double hiV = loV;
                auto probeT = [&](double ts) {
                    const double v = sampleVoltage(ch, ts);
                    loV = std::min(loV, v);
                    hiV = std::max(hiV, v);
                };
                probeT(tb1);
                for(int s = 1; s < 16; ++s) {
                    probeT(tb0 + (static_cast<double>(s) / 16.0) * (tb1 - tb0));
                }
                if(freqHz > 0.0 && (tb1 - tb0) >= period * 0.5) {
                    const double baseCycles = (tb0 + trace.time - trace.skew[ch]) * freqHz +
                                              channel.phaseRadians / kTau;
                    const double baseFloor = std::floor(baseCycles);
                    for(double kp : kKeyPhases) {
                        double c = baseFloor + kp;
                        if(c < baseCycles) c += 1.0;
                        const double ts = tb0 + (c - baseCycles) * period;
                        if(ts >= tb0 && ts <= tb1) {
                            probeT(ts);
                        }
                    }
                }
                rawVolts[b * 2U] = loV;
                rawVolts[b * 2U + 1U] = hiV;
            }
        }
    } else {
        for(std::size_t i = 0; i < kRefSampleCount; ++i) {
            const double frac = static_cast<double>(i) / static_cast<double>(kRefSampleCount - 1U);
            rawVolts[i] = sampleVoltage(ch, t0 + frac * span);
        }
    }

    double maxAbsV = 0.0;
    for(double v : rawVolts) {
        if(std::isfinite(v)) {
            maxAbsV = std::max(maxAbsV, std::fabs(v));
        }
    }
    const double scaleV = std::clamp(maxAbsV, 1.0e-6, 1.0e9);
    for(std::size_t i = 0; i < kRefSampleCount; ++i) {
        const double v = std::isfinite(rawVolts[i]) ? rawVolts[i] : 0.0;
        const double scaled = std::clamp((v / scaleV) * 32767.0, -32767.0, 32767.0);
        refSamples_[i] = static_cast<std::int16_t>(std::lround(scaled));
    }
    refStartTime_ = t0;
    refSpanSeconds_ = span;
    refVoltageScale_ = scaleV;
    refPeakMode_ = usePeakMode;
    refCapturedInverted_ = channel.invert;
    refVoltsPerDiv_ = static_cast<float>(channel.voltsPerDivision * probe);
    refSecPerDiv_ = static_cast<float>(secondsPerDivision());
    refChannel_ = static_cast<std::uint8_t>(ch);
    refValid_ = true;
    ++refGeneration_;
    auto previous = settings_;
    settings_.refEnabled = true;
    commit(std::move(previous));
    addNotification(NotificationSeverity::Info, "Reference waveform captured", true);
}

void ScopeModel::toggleRefWaveform()
{
    if(!refValid_) {
        captureRefWaveform();
        return;
    }
    auto previous = settings_;
    settings_.refEnabled = !settings_.refEnabled;
    commit(std::move(previous));
}

void ScopeModel::clearRefWaveform()
{
    refValid_ = false;
    refPeakMode_ = false;
    refCapturedInverted_ = false;
    refVoltageScale_ = 1.0;
    refStartTime_ = -5.0e-6;
    refSpanSeconds_ = 10.0e-6;
    refSamples_.fill(0);
    ++refGeneration_;
    auto previous = settings_;
    settings_.refEnabled = false;
    commit(std::move(previous));
    addNotification(NotificationSeverity::Info, "Reference waveform cleared", true);
}

void ScopeModel::showInfoToast(std::string_view text)
{
    if(text.empty()) return;
    toastState_.text = text;
    toastState_.visible = true;
    toastState_.remainingSeconds = 3.2;
    markRevisionChanged();
}

void ScopeModel::tickToast(double deltaSeconds)
{
    if(!toastState_.visible || !std::isfinite(deltaSeconds) || deltaSeconds <= 0.0) {
        return;
    }
    toastState_.remainingSeconds -= deltaSeconds;
    if(toastState_.remainingSeconds <= 0.0) {
        toastState_.remainingSeconds = 0.0;
        toastState_.visible = false;
        toastState_.text.clear();
        markRevisionChanged();
    }
}

void ScopeModel::stepChannelScale(int steps)
{
    if(steps == 0) return;
    auto previous = settings_;
    stepScale(steps);
    commit(std::move(previous));
}

void ScopeModel::stepTimebasePublic(int steps)
{
    if(steps == 0) return;
    auto previous = settings_;
    stepTimebase(steps);
    commit(std::move(previous));
}

void ScopeModel::setZoomWindow(double centerFraction, double widthFraction)
{
    if(std::isfinite(centerFraction) && std::isfinite(widthFraction)) {
        auto previous = settings_;
        auto& zoom = settings_.zoom;
        zoom.widthFraction = std::clamp(widthFraction, 0.01, 1.0);
        const double halfWidth = zoom.widthFraction * 0.5;
        zoom.centerFraction = std::clamp(centerFraction, halfWidth, 1.0 - halfWidth);
        settings_.zoom.secondsPerDivision = zoom.widthFraction * secondsPerDivision();
        settings_.zoomTimebaseIndex = nearestTimebaseIndex(settings_.zoom.secondsPerDivision);
        commitContinuous(EditGroup::ZoomWindow, 0, std::move(previous));
    }
}

void ScopeModel::setZoomTimebaseIndex(int index)
{
    if(index < 0 || static_cast<std::size_t>(index) >= kSecondsPerDivision.size()) {
        return;
    }
    auto previous = settings_;
    settings_.zoomTimebaseIndex = index;
    settings_.zoom.secondsPerDivision = kSecondsPerDivision[static_cast<std::size_t>(index)];
    settings_.zoom.widthFraction = std::clamp(settings_.zoom.secondsPerDivision / secondsPerDivision(), 0.01, 1.0);
    settings_.zoom.centerFraction = std::clamp(settings_.zoom.centerFraction,
        settings_.zoom.widthFraction * 0.5, 1.0 - settings_.zoom.widthFraction * 0.5);
    commit(std::move(previous));
}

void ScopeModel::setAcquisitionMode(AcquisitionMode mode, std::size_t averageCount)
{
    auto previous = settings_;
    settings_.acquisitionMode = mode;
    settings_.averageCount = std::clamp(averageCount, std::size_t{2}, std::size_t{64});
    commit(std::move(previous));
}

void ScopeModel::setMemoryDepth(MemoryDepth depth)
{
    auto previous = settings_;
    settings_.memoryDepth = depth;
    commit(std::move(previous));
}

void ScopeModel::setSpectrumWindow(SpectrumWindow window)
{
    auto previous = settings_;
    settings_.spectrumWindow = window;
    commit(std::move(previous));
}

void ScopeModel::setSpectrumFftSize(SpectrumFftSize size)
{
    auto previous = settings_;
    settings_.spectrumFftSize = size;
    commit(std::move(previous));
}

void ScopeModel::setSpectrumAvgMode(SpectrumAvgMode mode)
{
    auto previous = settings_;
    settings_.spectrumAvgMode = mode;
    commit(std::move(previous));
}

void ScopeModel::resetSpectrumAverage()
{
    ++spectrumAvgResetGen_;
    markRevisionChanged();
}

void ScopeModel::configureTrigger(TriggerType type, TriggerSlope slope, PulseCondition condition,
                                  double pulseWidthSeconds, bool noiseReject)
{
    if(!std::isfinite(pulseWidthSeconds) || pulseWidthSeconds <= 0.0) {
        return;
    }
    auto previous = settings_;
    settings_.triggerType = type;
    settings_.triggerSlope = slope;
    settings_.triggerRising = slope != TriggerSlope::Falling;
    settings_.pulseCondition = condition;
    settings_.pulseWidthSeconds = std::clamp(pulseWidthSeconds, 1e-9, 1.0);
    settings_.triggerNoiseReject = noiseReject;
    commit(std::move(previous));
}

bool ScopeModel::addMeasurementItem(std::size_t source, MeasurementType type)
{
    if(source >= kTraceCount || (source == kChannelCount && !mathEnabled()) ||
       settings_.measurementResults.full() || settings_.analysis.full()) {
        return false;
    }
    auto previous = settings_;
    MeasurementResult result;
    result.source = source;
    result.type = type;
    const double initial = measurementValue(source, type);
    result.current = initial;
    if(std::isfinite(initial)) {
        result.valid = true;
        result.count = 1;
        result.mean = initial;
        result.minimum = initial;
        result.maximum = initial;
        result.standardDeviation = 0.0;
        result.sumSquaredDelta = 0.0;
    }
    settings_.measurementResults.push_back(result);
    settings_.analysis.push_back({AnalysisKind::ConfiguredMeasurement, settings_.measurementResults.size() - 1});
    commit(std::move(previous));
    return true;
}

bool ScopeModel::removeMeasurementItem(std::size_t index)
{
    if(index >= settings_.measurementResults.size()) {
        return false;
    }
    auto previous = settings_;
    settings_.measurementResults.erase(index);
    for(std::size_t i = 0; i < settings_.analysis.size();) {
        auto& item = settings_.analysis[i];
        if(item.kind == AnalysisKind::ConfiguredMeasurement) {
            if(item.index == index) {
                settings_.analysis.erase(i);
                continue;
            }
            if(item.index > index) {
                --item.index;
            }
        }
        ++i;
    }
    commit(std::move(previous));
    return true;
}

void ScopeModel::clearMeasurementItems()
{
    if(settings_.measurementResults.empty() && !hasAnalysis(AnalysisKind::Measurement)) {
        return;
    }
    auto previous = settings_;
    settings_.measurementResults.clear();
    for(std::size_t i = 0; i < settings_.analysis.size();) {
        if(settings_.analysis[i].kind == AnalysisKind::ConfiguredMeasurement ||
           settings_.analysis[i].kind == AnalysisKind::Measurement) {
            settings_.analysis.erase(i);
        }
        else {
            ++i;
        }
    }
    commit(std::move(previous));
}

void ScopeModel::setCursorTracking(bool enabled, std::size_t channel)
{
    if(channel >= kTraceCount || (channel == kChannelCount && !mathEnabled())) {
        return;
    }
    auto previous = settings_;
    settings_.cursorTrackWaveform = enabled;
    settings_.cursorTrackChannel = channel;
    commit(std::move(previous));
}

void ScopeModel::configureMath(bool enabled, MathOperation operation, std::size_t sourceA, std::size_t sourceB)
{
    if(sourceA >= kChannelCount || sourceB >= kChannelCount ||
       (enabled && !settings_.mathEnabled && settings_.analysis.full())) {
        return;
    }
    auto previous = settings_;
    settings_.mathEnabled = enabled;
    settings_.mathOperation = operation;
    settings_.mathSourceA = sourceA;
    settings_.mathSourceB = sourceB;
    if(previous.mathEnabled != enabled) {
        if(enabled) {
            settings_.analysis.push_back({AnalysisKind::Math, 0});
        }
        else {
            for(std::size_t i = 0; i < settings_.analysis.size(); ++i) {
                if(settings_.analysis[i].kind == AnalysisKind::Math) {
                    settings_.analysis.erase(i);
                    break;
                }
            }
            if(settings_.measurementSource == kChannelCount) {
                settings_.measurementSource = 0;
            }
            if(settings_.cursorTrackChannel == kChannelCount) {
                settings_.cursorTrackChannel = 0;
            }
        }
        reflowDiagrams(kChannelCount);
    }
    commit(std::move(previous));
}

void ScopeModel::selectPage(MenuPage page)
{
    if(pageName(page).empty() || (page == MenuPage::Math && !mathEnabled())) {
        return;
    }
    if(page_ != page) {
        page_ = page;
        section_ = 0;
        activeTile_ = 0;
    }
    menuOpen_ = true;
}

void ScopeModel::stepScale(int steps)
{
    auto& channel = settings_.channels[selectedChannel_];
    channel.scaleIndex = boundedStep(channel.scaleIndex, steps, static_cast<int>(kVoltsPerDivision.size()));
    channel.voltsPerDivision = kVoltsPerDivision[channel.scaleIndex];
}

void ScopeModel::stepTimebase(int steps)
{
    const double oldScale = secondsPerDivision();
    settings_.timebaseIndex = boundedStep(
        settings_.timebaseIndex, steps, static_cast<int>(kSecondsPerDivision.size()));
    if(oldScale == secondsPerDivision()) {
        return;
    }
    settings_.zoom.secondsPerDivision = settings_.zoom.widthFraction * secondsPerDivision();
    settings_.zoomTimebaseIndex = nearestTimebaseIndex(settings_.zoom.secondsPerDivision);
    const double referenceDiv = (settings_.horizontalReference - 1) * (kHorizontalDivisions / 2);
    const double referenceTime = (referenceDiv + horizontalPositionDivisions()) * oldScale;
    settings_.horizontalPosition = std::clamp(referenceTime / secondsPerDivision() - referenceDiv, -5.0, 5.0);
}

void ScopeModel::stepSpectrumSpan(int steps)
{
    settings_.spectrumSpanIndex = boundedStep(settings_.spectrumSpanIndex, steps,
                                             static_cast<int>(kSimulationSpectrumSpansHz.size()));
}

void ScopeModel::autoset()
{
    const auto selectedMetrics = measurements(selectedChannel_);
    const double activeFreq = externalCaptureActive_ && selectedMetrics.frequencyHz > 0.0
                                  ? selectedMetrics.frequencyHz
                                  : channels()[selectedChannel_].frequencyHz;
    const double period = 1.0 / std::max(activeFreq, 1.0);
    const double desiredTimebase = period * 0.2;
    int timebase = 0;
    double timebaseError = std::numeric_limits<double>::infinity();
    for(std::size_t i = 0; i < kSecondsPerDivision.size(); ++i) {
        const double error = std::abs(std::log(kSecondsPerDivision[i] / desiredTimebase));
        if(error < timebaseError) {
            timebase = static_cast<int>(i);
            timebaseError = error;
        }
    }
    settings_.timebaseIndex = timebase;
    settings_.horizontalPosition = 0.0;
    for(auto& channel : settings_.channels) {
        if(!channel.enabled) {
            continue;
        }
        const auto chIdx = static_cast<std::size_t>(&channel - settings_.channels.data());
        const auto metrics = measurements(chIdx);
        const double probe = probeRatioScale(channel.probeRatioIndex);
        const double vpp = externalCaptureActive_ && metrics.peakToPeakVolts > 1e-6
                               ? (metrics.peakToPeakVolts / probe)
                               : channel.peakToPeakVolts;
        const double targetScale = std::max(vpp / 4.0, kVoltsPerDivision.front());
        int scale = 0;
        double scaleError = std::numeric_limits<double>::infinity();
        for(std::size_t i = 0; i < kVoltsPerDivision.size(); ++i) {
            const double error = std::abs(std::log(kVoltsPerDivision[i] / targetScale));
            if(error < scaleError) {
                scale = static_cast<int>(i);
                scaleError = error;
            }
        }
        channel.scaleIndex = scale;
        channel.voltsPerDivision = kVoltsPerDivision[static_cast<std::size_t>(scale)];
        channel.offsetDivisions = 0.0;
        channel.offsetVolts = -metrics.meanVolts / probe;
    }
    settings_.triggerSource = selectedChannel_;
    settings_.triggerRising = true;
    settings_.triggerSlope = TriggerSlope::Rising;
    settings_.triggerType = TriggerType::Edge;
    settings_.triggerLevel = measurements(selectedChannel_).meanVolts;
    setCaptureMode(CaptureMode::Auto);
    settings_.zoom.widthFraction = 0.2;
    settings_.zoom.centerFraction = 0.5;
    settings_.zoom.secondsPerDivision = 0.2 * secondsPerDivision();
    settings_.zoomTimebaseIndex = nearestTimebaseIndex(settings_.zoom.secondsPerDivision);
    addNotification(NotificationSeverity::Info, "Autoset complete", true);
}

void ScopeModel::dispatch(UiAction action, int index, int direction)
{
    const auto previousRevision = revision_;
    const auto previousHistory = historyIndex();
    const auto previousTriggerState = triggerState_;
    const auto previousPage = page_;
    const bool previousMenuOpen = menuOpen_;
    const auto previousChannel = selectedChannel_;
    const int previousSection = section_;
    if(action == UiAction::Toolbar) {
        if(index >= 0 && index <= static_cast<int>(ToolbarCommand::Settings)) {
            useToolbar(static_cast<ToolbarCommand>(index));
        }
        if(revision_ == previousRevision &&
           (page_ != previousPage || menuOpen_ != previousMenuOpen || selectedChannel_ != previousChannel ||
            section_ != previousSection || historyIndex() != previousHistory ||
            triggerState_ != previousTriggerState)) {
            markRevisionChanged();
        }
        return;
    }

    auto previous = settings_;
    switch(action) {
        case UiAction::RunStop: toggleRunning(); break;
        case UiAction::AutoSetup: autoset(); break;
        case UiAction::Single: setCaptureMode(CaptureMode::Single); break;
        case UiAction::Force: forceTrigger(); break;
        case UiAction::SelectChannel:
            if(index >= 0 && index < static_cast<int>(kChannelCount)) {
                selectedChannel_ = static_cast<std::size_t>(index);
            }
            break;
        case UiAction::ToggleChannel:
            if(index >= 0 && index < static_cast<int>(kChannelCount)) {
                toggleChannel(static_cast<std::size_t>(index));
            }
            break;
        case UiAction::SelectPage:
            if(index >= 0 && index <= static_cast<int>(MenuPage::Bus)) {
                selectPage(static_cast<MenuPage>(index));
            }
            break;
        case UiAction::SelectSection:
            if(index >= 0 && ((page_ == MenuPage::Vertical && index < 5) ||
                              (page_ == MenuPage::Bus && index < 3) ||
                              (page_ == MenuPage::SaveRecall && index < 2))) {
                section_ = index;
                activeTile_ = 0;
            }
            break;
        case UiAction::ToggleMenu: menuOpen_ = !menuOpen_; break;
        case UiAction::CloseMenu: menuOpen_ = false; break;
        case UiAction::TileActivate: editTile(index, direction); break;
        case UiAction::SelectDiagramSet:
            if(index >= 0 && static_cast<std::size_t>(index) < diagramSets().size()) {
                settings_.activeDiagramSet = static_cast<std::size_t>(index);
            }
            break;
        case UiAction::AddDiagramSet: addDiagramSet(); break;
        case UiAction::CloseDiagramSet:
            if(index > 0) {
                closeDiagramSet(static_cast<std::size_t>(index));
            }
            break;
        case UiAction::Toolbar: break;
    }
    commit(std::move(previous));
    if(revision_ == previousRevision &&
       (page_ != previousPage || menuOpen_ != previousMenuOpen || selectedChannel_ != previousChannel ||
        section_ != previousSection || historyIndex() != previousHistory ||
        triggerState_ != previousTriggerState)) {
        markRevisionChanged();
    }
}

void ScopeModel::useToolbar(ToolbarCommand command)
{
    if(!toolbarState(command).enabled) {
        return;
    }
    if(command == ToolbarCommand::Undo) {
        restore(undo_, redo_);
        return;
    }
    if(command == ToolbarCommand::Redo) {
        restore(redo_, undo_);
        return;
    }

    auto previous = settings_;
    switch(command) {
        case ToolbarCommand::Measure:
            settings_.measurementSource = selectedChannel_;
            selectPage(MenuPage::Measurement);
            addMeasurement();
            break;
        case ToolbarCommand::Zoom: settings_.zoom.active = !settings_.zoom.active; break;
        case ToolbarCommand::AddSpectrum: toggleAnalysis(AnalysisKind::Spectrum); break;
        case ToolbarCommand::Delete: deleteAnalysis(); break;
        case ToolbarCommand::AddCursor:
            toggleAnalysis(AnalysisKind::Cursors);
            page_ = MenuPage::Cursor;
            section_ = 0;
            activeTile_ = 0;
            break;
        case ToolbarCommand::RunStop: toggleRunning(); break;
        case ToolbarCommand::Preset:
            settings_ = Settings{};
            selectedChannel_ = 0;
            page_ = MenuPage::Vertical;
            section_ = 0;
            activeTile_ = 0;
            menuOpen_ = false;
            addNotification(NotificationSeverity::Info, "Preset restored", true);
            break;
        case ToolbarCommand::Settings: selectPage(MenuPage::Settings); break;
        case ToolbarCommand::Undo:
        case ToolbarCommand::Redo:
        case ToolbarCommand::Annotate: break;
    }
    commit(std::move(previous));
    if(command == ToolbarCommand::Preset) {
        resetAcquisition();
    }
}

bool ScopeModel::hasAnalysis(AnalysisKind kind) const
{
    return std::any_of(settings_.analysis.begin(), settings_.analysis.end(), [kind](const auto& object) {
        return object.kind == kind;
    });
}

void ScopeModel::toggleAnalysis(AnalysisKind kind)
{
    auto& objects = settings_.analysis;
    const auto found = std::find(objects.begin(), objects.end(), AnalysisObject{kind, 0});
    if(found == objects.end()) {
        objects.push_back({kind, 0});
    }
    else {
        objects.erase(found);
    }
}

void ScopeModel::addMeasurement()
{
    auto& objects = settings_.analysis;
    const AnalysisObject measurement{AnalysisKind::Measurement, selectedChannel_};
    if(std::find(objects.begin(), objects.end(), measurement) == objects.end()) {
        objects.push_back(measurement);
    }
}

void ScopeModel::deleteAnalysis()
{
    if(settings_.analysis.empty()) {
        if(!settings_.measurementResults.empty()) {
            settings_.measurementResults.pop_back();
        }
        return;
    }
    const auto object = settings_.analysis.back();
    if(object.kind == AnalysisKind::DiagramSet) {
        closeDiagramSet(object.index);
    }
    else if(object.kind == AnalysisKind::Math) {
        settings_.analysis.pop_back();
        settings_.mathEnabled = false;
        reflowDiagrams(kChannelCount);
    }
    else if(object.kind == AnalysisKind::ConfiguredMeasurement) {
        const std::size_t targetIndex = object.index;
        settings_.analysis.pop_back();
        if(targetIndex < settings_.measurementResults.size()) {
            settings_.measurementResults.erase(targetIndex);
            for(auto& entry : settings_.analysis) {
                if(entry.kind == AnalysisKind::ConfiguredMeasurement && entry.index > targetIndex) {
                    --entry.index;
                }
            }
        }
    }
    else {
        settings_.analysis.pop_back();
    }
}

void ScopeModel::toggleChannel(std::size_t ch)
{
    settings_.channels[ch].enabled = !channels()[ch].enabled;
    selectedChannel_ = ch;
    reflowDiagrams(ch);
}

void ScopeModel::reflowDiagrams(std::size_t changedChannel)
{
    StaticVector<std::uint32_t, kDiagramCapacity> automatic;
    std::uint32_t enabled = 0;
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        if(channels()[ch].enabled) {
            automatic.push_back(channelBit(ch));
            enabled |= channelBit(ch);
        }
    }
    if(mathEnabled()) {
        automatic.push_back(channelBit(kChannelCount));
        enabled |= channelBit(kChannelCount);
    }
    if(automatic.size() == 3 && !mathEnabled()) {
        std::rotate(automatic.begin(), automatic.begin() + 1, automatic.end());
    }

    const auto bit = channelBit(changedChannel);
    for(std::size_t set = 0; set < diagramSets().size(); ++set) {
        auto& masks = settings_.diagramSets[set].masks;
        for(auto& mask : masks) {
            mask &= ~(std::uint32_t{1} << kChannelCount);
        }
        masks.erase(std::remove(masks.begin(), masks.end(), 0U), masks.end());
        switch(settings_.diagramArrangements[set]) {
            case DiagramArrangement::Auto: masks = automatic; break;
            case DiagramArrangement::Overlay:
                masks.clear();
                if(enabled) {
                    masks.push_back(enabled);
                }
                break;
            case DiagramArrangement::Manual:
                if(changedChannel == kChannelCount) {
                    if(mathEnabled() && !masks.empty()) {
                        masks[0] |= channelBit(kChannelCount);
                    }
                }
                else if(enabled & bit) {
                    masks.push_back(bit);
                }
                else {
                    for(auto& mask : masks) {
                        mask &= ~bit;
                    }
                    masks.erase(std::remove(masks.begin(), masks.end(), 0U), masks.end());
                }
                break;
        }
    }
}

void ScopeModel::addDiagramSet()
{
    DiagramSetState set;
    set.name.format("Diagram Set %u", static_cast<unsigned>(settings_.nextDiagramSetNumber++));
    std::uint32_t enabled = 0;
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        if(channels()[ch].enabled) {
            enabled |= channelBit(ch);
        }
    }
    if(mathEnabled()) {
        enabled |= channelBit(kChannelCount);
    }
    if(enabled) {
        set.masks.push_back(enabled);
    }
    settings_.activeDiagramSet = diagramSets().size();
    settings_.diagramSets.push_back(std::move(set));
    settings_.diagramArrangements.push_back(DiagramArrangement::Overlay);
    settings_.analysis.push_back({AnalysisKind::DiagramSet, activeDiagramSet()});
}

void ScopeModel::closeDiagramSet(std::size_t index)
{
    if(index == 0 || index >= diagramSets().size()) {
        return;
    }
    settings_.diagramSets.erase(index);
    settings_.diagramArrangements.erase(index);
    if(activeDiagramSet() >= index) {
        --settings_.activeDiagramSet;
    }
    auto& objects = settings_.analysis;
    objects.erase(std::remove(objects.begin(), objects.end(), AnalysisObject{AnalysisKind::DiagramSet, index}),
                  objects.end());
    for(auto& object : objects) {
        if(object.kind == AnalysisKind::DiagramSet && object.index > index) {
            --object.index;
        }
    }
}

void ScopeModel::dropChannel(std::size_t ch, std::size_t targetDiagram, DropZone zone)
{
    const auto& original = diagramSets()[activeDiagramSet()].masks;
    const bool enabledTrace = ch < kChannelCount ? channels()[ch].enabled :
        (ch == kChannelCount && mathEnabled());
    const std::size_t traceCapacity = kChannelCount + (mathEnabled() ? 1U : 0U);
    if(ch >= kTraceCount || !enabledTrace || targetDiagram >= original.size() ||
       (zone != DropZone::Overlay && original.size() >= traceCapacity)) {
        return;
    }
    const auto bit = channelBit(ch);
    if(zone != DropZone::Overlay && original[targetDiagram] == bit) {
        return;
    }
    auto previous = settings_;
    auto& masks = settings_.diagramSets[activeDiagramSet()].masks;
    for(auto& mask : masks) {
        mask &= ~bit;
    }
    if(zone == DropZone::Overlay) {
        masks[targetDiagram] |= bit;
    }
    else {
        const bool before = zone == DropZone::Left || zone == DropZone::Above;
        masks.insert(masks.begin() + targetDiagram + (before ? 0 : 1), bit);
    }
    masks.erase(std::remove(masks.begin(), masks.end(), 0U), masks.end());
    settings_.diagramArrangements[activeDiagramSet()] = DiagramArrangement::Manual;
    commit(std::move(previous));
}

} // namespace freescope
