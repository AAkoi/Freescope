#include "scope_model_internal.hpp"

#include "core_fft.hpp"

#include <cmath>
#include <tuple>

namespace freescope {

using namespace scope_model_internal;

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
bool ScopeModel::isUnifiedTimebaseMode() const
{
    const auto& sets = settings_.diagramSets;
    const std::size_t active = std::min(settings_.activeDiagramSet, sets.empty() ? 0U : sets.size() - 1U);
    return sets.empty() || sets[active].masks.size() <= 1U;
}
int ScopeModel::channelTimebaseIndex(std::size_t ch) const
{
    if(isUnifiedTimebaseMode()) {
        return std::clamp(settings_.timebaseIndex, 0, static_cast<int>(kTimebaseCount) - 1);
    }
    if(ch == kChannelCount) {
        ch = settings_.mathSourceA;
    }
    if(ch >= kChannelCount) {
        return std::clamp(settings_.timebaseIndex, 0, static_cast<int>(kTimebaseCount) - 1);
    }
    return std::clamp<int>(settings_.channelTimebaseIndex[ch], 0, static_cast<int>(kTimebaseCount) - 1);
}
double ScopeModel::channelSecondsPerDivision(std::size_t ch) const
{
    return kSecondsPerDivision[static_cast<std::size_t>(channelTimebaseIndex(ch))];
}
bool ScopeModel::hasMixedTimebases() const
{
    if(isUnifiedTimebaseMode()) return false;
    const auto& sets = settings_.diagramSets;
    const std::size_t active = std::min(settings_.activeDiagramSet, sets.size() - 1U);
    int firstTb = -1;
    for(const std::uint32_t mask : sets[active].masks) {
        for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
            if((mask & (1U << ch)) != 0U) {
                const int tb = channelTimebaseIndex(ch);
                if(firstTb < 0) firstTb = tb;
                else if(tb != firstTb) return true;
                break;
            }
        }
    }
    return false;
}
double ScopeModel::horizontalPositionDivisions() const { return settings_.horizontalPosition; }
std::uint16_t ScopeModel::channelLabelPosX(std::size_t ch) const
{
    return ch < kChannelCount ? channelLabelPosX_[ch] : 180U;
}
std::uint16_t ScopeModel::channelLabelPosY(std::size_t ch) const
{
    return ch < kChannelCount ? channelLabelPosY_[ch] : 120U;
}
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

    if(refChannel_ >= kChannelCount) {
        const bool useLiveMath = mathEnabled() && mathOperation() != MathOperation::Fft;
        const double d0 = useLiveMath
                              ? displayDivisions(kChannelCount, loV)
                              : (loV / std::max(static_cast<double>(refVoltsPerDiv_), 1e-12));
        const double d1 = useLiveMath
                              ? displayDivisions(kChannelCount, hiV)
                              : (hiV / std::max(static_cast<double>(refVoltsPerDiv_), 1e-12));
        if(!std::isfinite(d0) || !std::isfinite(d1)) {
            return false;
        }
        outLoDiv = std::clamp(std::min(d0, d1), -1000.0, 1000.0);
        outHiDiv = std::clamp(std::max(d0, d1), -1000.0, 1000.0);
        return true;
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

double ScopeModel::maxAdcSampleRateHz() const
{
    std::size_t activeAnalog = 0U;
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        if(settings_.channels[ch].enabled) ++activeAnalog;
    }
    if(activeAnalog <= 1U) return 1.0e9;
    if(activeAnalog == 2U) return 500.0e6;
    return 250.0e6;
}

double ScopeModel::manualSampleRateHz() const
{
    if(settings_.manualSampleRateIndex < kManualSampleRateOptionsHz.size()) {
        return kManualSampleRateOptionsHz[settings_.manualSampleRateIndex];
    }
    return 0.0;
}

double ScopeModel::effectiveSampleRateHz() const
{
    if(externalCaptureActive_ && externalCapture_.channelCount != 0U) {
        if(externalCapture_.adcSampleRateHz > 0.0 && std::isfinite(externalCapture_.adcSampleRateHz)) {
            return externalCapture_.adcSampleRateHz;
        }
        return externalCapture_.channels[0].sampleRateHz;
    }
    if(settings_.manualSampleRateIndex > 0U &&
       settings_.manualSampleRateIndex < kManualSampleRateOptionsHz.size()) {
        return snapHardwareSampleRateHz(
            kManualSampleRateOptionsHz[settings_.manualSampleRateIndex], maxAdcSampleRateHz());
    }
    const double screenSpan = std::max(1e-12, static_cast<double>(kHorizontalDivisions) * secondsPerDivision());
    const std::size_t targetPts = targetRecordLength();
    const double nominalPts = (targetPts == 4096U) ? 4000.0 :
                              (targetPts == 65536U ? 64000.0 :
                              (targetPts == 1048576U ? 1000000.0 : static_cast<double>(targetPts)));
    return snapHardwareSampleRateHz(nominalPts / screenSpan, maxAdcSampleRateHz());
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
        sampleVoltage(settings_.cursorTrackChannel,
                      screenTimeForChannel(settings_.cursorTrackChannel, settings_.cursorX[index]))
        : settings_.cursorY[index];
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
    double fs = offlineSpectrumSampleRateHz(effectiveSampleRateHz(), spectrumSpanHz());
    if(externalCaptureActive_ && selectedChannel_ < externalCapture_.channelCount) {
        const auto& cap = externalCapture_.channels[selectedChannel_];
        if(cap.samples != nullptr && cap.sampleCount >= 64U && cap.sampleRateHz > 0.0) {
            while(n > cap.sampleCount && n > 64U) n >>= 1;
            const std::size_t decim = externalSpectrumDecimation(
                cap.sampleCount, n, cap.sampleRateHz, spectrumSpanHz());
            fs = cap.sampleRateHz / static_cast<double>(decim);
        }
    }
    return spectrumWindowEnbwBins(settings_.spectrumWindow, n) * (fs / static_cast<double>(n));
}
std::uint64_t ScopeModel::historyIndex() const
{
    if(externalCaptureActive_ && externalHistoryLatest_ > 0U) {
        return externalHistoryCurrent_;
    }
    return currentTrace().index;
}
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
            double maxTb = 0.0;
            for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
                if(settings_.channels[ch].enabled) {
                    maxTb = std::max(maxTb, channelSecondsPerDivision(ch));
                }
            }
            if(!(maxTb > 0.0)) {
                maxTb = secondsPerDivision();
            }
            const double screenSpan = 10.0 * maxTb;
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
                const double omega = kTau * mathReferenceFrequencyHz(mathSourceA());
                const double vPerSecDiv = scaleA * std::max(omega, 1.0);
                return volts / std::max(vPerSecDiv, 1e-12);
            }
            case MathOperation::Integrate: {
                const double omega = kTau * mathReferenceFrequencyHz(mathSourceA());
                const double vSecDiv = scaleA / std::max(omega, 1.0);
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

bool ScopeModel::fftMagnitudes(double* bins, std::size_t capacity, SpectrumAxis& axis) const
{
    return calculateFft(*this, bins, capacity, axis);
}

void ScopeModel::setRefSource(std::size_t source)
{
    const bool allowMath = mathEnabled() && mathOperation() != MathOperation::Fft;
    if(source >= kChannelCount && !allowMath) {
        return;
    }
    const std::size_t maxSource = allowMath ? kChannelCount : (kChannelCount - 1U);
    const std::uint8_t next = static_cast<std::uint8_t>(std::min(source, maxSource));
    if(refSource_ == next) {
        return;
    }
    refSource_ = next;
    markRevisionChanged();
}

void ScopeModel::captureRefWaveform()
{
    captureRefWaveform(refSource_);
}

bool ScopeModel::exportRefWaveform(RefWaveformExport& out) const
{
    out = RefWaveformExport{};
    if(!refValid_) {
        return false;
    }
    out.valid = true;
    out.channel = refChannel_;
    out.peakMode = refPeakMode_;
    out.capturedInverted = refCapturedInverted_;
    out.voltageScale = refVoltageScale_;
    out.startTime = refStartTime_;
    out.spanSeconds = refSpanSeconds_;
    out.voltsPerDiv = refVoltsPerDiv_;
    out.secPerDiv = refSecPerDiv_;
    constexpr std::size_t kOut = RefWaveformExport::kExportSamples;
    if(refPeakMode_) {
        constexpr std::size_t kOutPairs = kOut / 2U;
        constexpr std::size_t kSrcPairs = kRefSampleCount / 2U;
        for(std::size_t p = 0; p < kOutPairs; ++p) {
            const std::size_t s0 = (p * kSrcPairs) / kOutPairs;
            const std::size_t s1 = std::max(s0 + 1U, ((p + 1U) * kSrcPairs) / kOutPairs);
            std::int16_t lo = refSamples_[s0 * 2U];
            std::int16_t hi = refSamples_[s0 * 2U + 1U];
            for(std::size_t s = s0 + 1U; s < s1 && s < kSrcPairs; ++s) {
                lo = std::min(lo, refSamples_[s * 2U]);
                hi = std::max(hi, refSamples_[s * 2U + 1U]);
            }
            out.samples[p * 2U] = lo;
            out.samples[p * 2U + 1U] = hi;
        }
    }
    else {
        for(std::size_t i = 0; i < kOut; ++i) {
            const std::size_t srcIdx = (i * (kRefSampleCount - 1U)) / (kOut - 1U);
            out.samples[i] = refSamples_[srcIdx];
        }
    }
    return true;
}

bool ScopeModel::importRefWaveform(const RefWaveformExport& in)
{
    if(!in.valid || in.channel >= kTraceCount ||
       !std::isfinite(in.voltageScale) || in.voltageScale <= 0.0 ||
       !std::isfinite(in.startTime) || !std::isfinite(in.spanSeconds) || in.spanSeconds <= 0.0 ||
       !std::isfinite(in.voltsPerDiv) || in.voltsPerDiv <= 0.0f ||
       !std::isfinite(in.secPerDiv) || in.secPerDiv <= 0.0f) {
        return false;
    }
    constexpr std::size_t kIn = RefWaveformExport::kExportSamples;
    if(in.peakMode) {
        constexpr std::size_t kInPairs = kIn / 2U;
        constexpr std::size_t kDstPairs = kRefSampleCount / 2U;
        for(std::size_t p = 0; p < kDstPairs; ++p) {
            const std::size_t src = std::min<std::size_t>((p * kInPairs) / kDstPairs, kInPairs - 1U);
            refSamples_[p * 2U] = in.samples[src * 2U];
            refSamples_[p * 2U + 1U] = in.samples[src * 2U + 1U];
        }
    }
    else {
        for(std::size_t i = 0; i < kRefSampleCount; ++i) {
            const double pos = (static_cast<double>(i) / static_cast<double>(kRefSampleCount - 1U)) *
                               static_cast<double>(kIn - 1U);
            const std::size_t i0 = static_cast<std::size_t>(pos);
            const std::size_t i1 = std::min<std::size_t>(i0 + 1U, kIn - 1U);
            const double frac = pos - static_cast<double>(i0);
            const double v = static_cast<double>(in.samples[i0]) +
                             (static_cast<double>(in.samples[i1]) - static_cast<double>(in.samples[i0])) * frac;
            refSamples_[i] = static_cast<std::int16_t>(std::clamp(std::lround(v), -32767L, 32767L));
        }
    }
    refChannel_ = in.channel;
    refPeakMode_ = in.peakMode;
    refCapturedInverted_ = in.capturedInverted;
    refVoltageScale_ = in.voltageScale;
    refStartTime_ = in.startTime;
    refSpanSeconds_ = in.spanSeconds;
    refVoltsPerDiv_ = in.voltsPerDiv;
    refSecPerDiv_ = in.secPerDiv;
    refValid_ = true;
    ++refGeneration_;
    markRevisionChanged();
    return true;
}

void ScopeModel::captureRefWaveform(std::size_t source)
{
    const bool allowMath = mathEnabled() && mathOperation() != MathOperation::Fft;
    if(source >= kTraceCount || (source == kChannelCount && !allowMath)) {
        return;
    }
    const std::size_t ch = source;
    refSource_ = static_cast<std::uint8_t>(ch);
    const bool isMath = (ch == kChannelCount);
    const double t0 = screenTime(0.0);
    const double span = screenTime(1.0) - t0;
    if(!(span > 0.0) || !std::isfinite(t0) || !std::isfinite(span)) {
        return;
    }
    const auto& channel = channels()[isMath ? mathSourceA() : ch];
    constexpr std::array<double, 4> kProbeScales{1.0, 10.0, 100.0, 1000.0};
    const double probe = isMath ? 1.0 : kProbeScales[static_cast<std::size_t>(std::clamp(channel.probeRatioIndex, 0, 3))];

    double freqHz = 0.0;
    if(isMath) {
        freqHz = measurements(kChannelCount).frequencyHz;
    } else if(externalCaptureActive_ && ch < externalCapture_.channelCount) {
        freqHz = rawMeasurements(ch).frequencyHz;
    } else {
        freqHz = channel.frequencyHz;
    }
    const double cyclesInSpan = (freqHz > 0.0 && std::isfinite(freqHz)) ? (span * freqHz) : 0.0;
    const bool extValid = !isMath && externalCaptureActive_ && ch < externalCapture_.channelCount &&
                          externalCapture_.channels[ch].samples != nullptr &&
                          externalCapture_.channels[ch].sampleCount >= 2U &&
                          externalCapture_.channels[ch].sampleRateHz > 0.0;
    const double rawSamplesInSpan = extValid ? (span * externalCapture_.channels[ch].sampleRateHz) : 0.0;
    const bool usePeakMode = isMath
        ? false
        : (extValid
            ? (rawSamplesInSpan > static_cast<double>(kRefSampleCount) &&
               (cyclesInSpan > 32.0 || cyclesInSpan <= 0.0 || rawSamplesInSpan >= 8192.0))
            : (cyclesInSpan > 32.0));

    std::array<double, kRefSampleCount> rawVolts{};
    if(usePeakMode) {
        constexpr std::size_t kPairs = kRefSampleCount / 2U;
        if(extValid && channel.coupling != Coupling::GND) {
            const auto& cap = externalCapture_.channels[ch];
            const double q8ToVolts = cap.voltsPerCode / 256.0;
            const double acShift = (channel.coupling == Coupling::AC && !externalCapture_.preProcessedAc)
                                       ? externalCaptureMeanVolts_[ch]
                                       : 0.0;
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
    refCapturedInverted_ = isMath ? false : channel.invert;
    refVoltsPerDiv_ = static_cast<float>(isMath ? std::max(scaleV / 4.0, 1e-3) : (channel.voltsPerDivision * probe));
    refSecPerDiv_ = static_cast<float>(secondsPerDivision());
    refChannel_ = static_cast<std::uint8_t>(ch);
    refValid_ = true;
    ++refGeneration_;
    auto previous = settings_;
    settings_.refEnabled = true;
    commit(std::move(previous));
    FixedString<63> msg;
    if(isMath) msg = "Reference M1 captured";
    else msg.format("Reference C%u captured", static_cast<unsigned>(ch + 1U));
    addNotification(NotificationSeverity::Info, msg.view(), true);
}

void ScopeModel::toggleRefWaveform()
{
    if(!refValid_) {
        captureRefWaveform(selectedChannel_);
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

} // namespace freescope
