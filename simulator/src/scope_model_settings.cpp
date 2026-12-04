#include "scope_model_internal.hpp"

#include <cmath>
#include <limits>
#include <tuple>

namespace freescope {

using namespace scope_model_internal;

namespace {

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
                 triggerDelay, triggerHoldoff, timebaseIndex, channelTimebaseIndex, horizontalPosition, horizontalReference,
                 cursorX, cursorY, spectrumSpanIndex, spectrumWindow, measurementEnabled,
                 zoom.active, zoom.centerFraction, zoom.widthFraction, zoom.secondsPerDivision, diagramSets,
                 diagramArrangements,
                 activeDiagramSet, nextDiagramSetNumber, analysis, language, brightness, presetSlot,
                 historyFrame, acquisitionMode, averageCount, triggerType, triggerSlope, pulseCondition,
                 pulseWidthSeconds, triggerNoiseReject, measurementResults, measurementSource,
                 measurementType, cursorTrackWaveform, cursorTrackChannel, mathEnabled, mathOperation,
                 mathSourceA, mathSourceB, zoomTimebaseIndex, memoryDepth, spectrumFftSize,
                 spectrumAvgMode, triggerUpperLevel, triggerLowerLevel, xyMode, refEnabled,
                 manualSampleRateIndex, display, bus) ==
        std::tie(other.channels, other.captureMode, other.running, other.triggerSource,
                 other.triggerRising, other.triggerLevel, other.triggerDelay, other.triggerHoldoff,
                 other.timebaseIndex, other.channelTimebaseIndex, other.horizontalPosition, other.horizontalReference,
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
                 other.xyMode, other.refEnabled, other.manualSampleRateIndex, other.display, other.bus);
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

void ScopeModel::syncUnifiedTimebaseIfNeeded()
{
    if(!isUnifiedTimebaseMode()) {
        settings_.timebaseIndex = channelTimebaseIndex(selectedChannel_);
    }
    settings_.zoom.secondsPerDivision = settings_.zoom.widthFraction * secondsPerDivision();
    settings_.zoomTimebaseIndex = nearestTimebaseIndex(settings_.zoom.secondsPerDivision);
}

bool ScopeModel::setTimebaseSecondsPerDivision(double secondsPerDivision)
{
    if(!std::isfinite(secondsPerDivision)) {
        return false;
    }
    for(std::size_t index = 0; index < kSecondsPerDivision.size(); ++index) {
        if(kSecondsPerDivision[index] == secondsPerDivision) {
            const double oldScale = this->secondsPerDivision();
            const int next = static_cast<int>(index);
            const bool unified = isUnifiedTimebaseMode();
            settings_.timebaseIndex = next;
            if(unified) {
                settings_.channelTimebaseIndex.fill(static_cast<std::int8_t>(next));
            }
            else {
                std::uint32_t paneMask = static_cast<std::uint32_t>(1U << selectedChannel_);
                const auto& masks = settings_.diagramSets[settings_.activeDiagramSet].masks;
                for(const std::uint32_t m : masks) {
                    if((m & (1U << selectedChannel_)) != 0U) {
                        paneMask = m;
                        break;
                    }
                }
                for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
                    if((paneMask & (1U << ch)) != 0U) {
                        settings_.channelTimebaseIndex[ch] = static_cast<std::int8_t>(next);
                    }
                }
            }
            if(unified && oldScale != secondsPerDivision) {
                const double referenceDiv = (settings_.horizontalReference - 1) * (kHorizontalDivisions / 2);
                const double referenceTime = (referenceDiv + horizontalPositionDivisions()) * oldScale;
                settings_.horizontalPosition = std::clamp(referenceTime / secondsPerDivision - referenceDiv, -5.0, 5.0);
            }
            settings_.zoom.secondsPerDivision = settings_.zoom.widthFraction * secondsPerDivision;
            settings_.zoomTimebaseIndex = nearestTimebaseIndex(settings_.zoom.secondsPerDivision);
            markRevisionChanged();
            return true;
        }
    }
    return false;
}

bool ScopeModel::setChannelTimebaseIndexDirect(std::size_t ch, int index)
{
    if(ch >= kChannelCount || index < 0 || index >= static_cast<int>(kTimebaseCount)) {
        return false;
    }
    const auto clamped = static_cast<std::int8_t>(index);
    bool changed = (settings_.channelTimebaseIndex[ch] != clamped);
    settings_.channelTimebaseIndex[ch] = clamped;
    if(ch == selectedChannel_) {
        if(settings_.timebaseIndex != index) {
            settings_.timebaseIndex = index;
            changed = true;
        }
        settings_.zoom.secondsPerDivision = settings_.zoom.widthFraction * secondsPerDivision();
        settings_.zoomTimebaseIndex = nearestTimebaseIndex(settings_.zoom.secondsPerDivision);
    }
    if(changed) {
        markRevisionChanged();
    }
    return true;
}

bool ScopeModel::setChannelTimebaseSecondsPerDivision(std::size_t ch, double secondsPerDivision)
{
    if(ch >= kChannelCount || !std::isfinite(secondsPerDivision)) {
        return false;
    }
    for(std::size_t index = 0; index < kSecondsPerDivision.size(); ++index) {
        if(kSecondsPerDivision[index] == secondsPerDivision) {
            const int next = static_cast<int>(index);
            if(isUnifiedTimebaseMode()) {
                return setTimebaseSecondsPerDivision(secondsPerDivision);
            }
            std::uint32_t paneMask = static_cast<std::uint32_t>(1U << ch);
            const auto& masks = settings_.diagramSets[settings_.activeDiagramSet].masks;
            for(const std::uint32_t m : masks) {
                if((m & (1U << ch)) != 0U) {
                    paneMask = m;
                    break;
                }
            }
            for(std::size_t c = 0; c < kChannelCount; ++c) {
                if((paneMask & (1U << c)) != 0U) {
                    settings_.channelTimebaseIndex[c] = static_cast<std::int8_t>(next);
                }
            }
            if((paneMask & (1U << selectedChannel_)) != 0U) {
                settings_.timebaseIndex = next;
                settings_.zoom.secondsPerDivision = settings_.zoom.widthFraction * secondsPerDivision;
                settings_.zoomTimebaseIndex = nearestTimebaseIndex(settings_.zoom.secondsPerDivision);
            }
            markRevisionChanged();
            return true;
        }
    }
    return false;
}

void ScopeModel::setChannelLabel(std::size_t ch, std::string_view label)
{
    if(ch >= kChannelCount) {
        return;
    }
    const FixedString<48> clean = sanitizeChannelLabel(label);
    if(settings_.channels[ch].label.view() == clean.view()) {
        return;
    }
    auto previous = settings_;
    settings_.channels[ch].label = clean.view();
    commit(std::move(previous));
}

void ScopeModel::setChannelLabelPos(std::size_t ch, std::uint16_t xMilli, std::uint16_t yMilli)
{
    if(ch >= kChannelCount) {
        return;
    }
    const auto cx = std::clamp<std::uint16_t>(xMilli, 60U, 940U);
    const auto cy = std::clamp<std::uint16_t>(yMilli, 60U, 900U);
    if(channelLabelPosX_[ch] == cx && channelLabelPosY_[ch] == cy) {
        return;
    }
    channelLabelPosX_[ch] = cx;
    channelLabelPosY_[ch] = cy;
    markRevisionChanged();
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
    syncUnifiedTimebaseIfNeeded();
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
            if(refSource_ == kChannelCount) {
                refSource_ = 0;
            }
        }
        reflowDiagrams(kChannelCount);
    }
    if((!enabled || operation == MathOperation::Fft) && refSource_ >= kChannelCount) {
        refSource_ = 0U;
    }
    commit(std::move(previous));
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
    const int next = boundedStep(
        settings_.timebaseIndex, steps, static_cast<int>(kSecondsPerDivision.size()));
    settings_.timebaseIndex = next;
    if(isUnifiedTimebaseMode()) {
        settings_.channelTimebaseIndex.fill(static_cast<std::int8_t>(next));
    }
    else {
        std::uint32_t paneMask = static_cast<std::uint32_t>(1U << selectedChannel_);
        const auto& masks = settings_.diagramSets[settings_.activeDiagramSet].masks;
        for(const std::uint32_t m : masks) {
            if((m & (1U << selectedChannel_)) != 0U) {
                paneMask = m;
                break;
            }
        }
        for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
            if((paneMask & (1U << ch)) != 0U) {
                settings_.channelTimebaseIndex[ch] = static_cast<std::int8_t>(next);
            }
        }
    }
    if(oldScale == secondsPerDivision()) {
        return;
    }
    settings_.zoom.secondsPerDivision = settings_.zoom.widthFraction * secondsPerDivision();
    settings_.zoomTimebaseIndex = nearestTimebaseIndex(settings_.zoom.secondsPerDivision);
    if(isUnifiedTimebaseMode()) {
        const double referenceDiv = (settings_.horizontalReference - 1) * (kHorizontalDivisions / 2);
        const double referenceTime = (referenceDiv + horizontalPositionDivisions()) * oldScale;
        settings_.horizontalPosition = std::clamp(referenceTime / secondsPerDivision() - referenceDiv, -5.0, 5.0);
    }
}

void ScopeModel::stepSpectrumSpan(int steps)
{
    settings_.spectrumSpanIndex = boundedStep(settings_.spectrumSpanIndex, steps,
                                             static_cast<int>(kSimulationSpectrumSpansHz.size()));
}

void ScopeModel::autoset()
{
    if(preAutoSetHook_ != nullptr) {
        preAutoSetHook_(preAutoSetCtx_);
    }
    std::size_t targetCh = selectedChannel_;
    if(targetCh >= kChannelCount || !settings_.channels[targetCh].enabled) {
        targetCh = kChannelCount;
        for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
            if(settings_.channels[ch].enabled) {
                targetCh = ch;
                break;
            }
        }
        if(targetCh >= kChannelCount) {
            settings_.channels[0].enabled = true;
            reflowDiagrams(0);
            targetCh = 0;
        }
        selectedChannel_ = targetCh;
    }
    const auto selectedMetrics = measurements(targetCh);
    const double activeFreq = externalCaptureActive_ && selectedMetrics.frequencyHz > 0.0
                                  ? selectedMetrics.frequencyHz
                                  : channels()[targetCh].frequencyHz;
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
    settings_.channelTimebaseIndex.fill(static_cast<std::int8_t>(timebase));
    settings_.horizontalPosition = 0.0;
    settings_.triggerDelay = 0.0;
    busPanSeconds_ = 0.0;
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
        /* measurements().meanVolts already includes invert sign and probe; undo sign to get raw offsetVolts,
           and snap near-zero AC mean (< 2% Vpp) to exact 0.0 V so repeated AutoSet is strictly idempotent. */
        const double rawMean = metrics.meanVolts * (channel.invert ? -1.0 : 1.0);
        const double deadband = 0.02 * std::max(vpp * probe, 1e-3);
        channel.offsetVolts = (std::abs(rawMean) < deadband) ? 0.0 : (-rawMean / probe);
    }
    settings_.triggerSource = targetCh;
    settings_.triggerRising = true;
    settings_.triggerSlope = TriggerSlope::Rising;
    settings_.triggerType = TriggerType::Edge;
    const double selDeadband = 0.02 * std::max(selectedMetrics.peakToPeakVolts, 1e-3);
    settings_.triggerLevel = (std::abs(selectedMetrics.meanVolts) < selDeadband) ? 0.0 : selectedMetrics.meanVolts;
    setCaptureMode(CaptureMode::Auto);
    settings_.zoom.widthFraction = 0.2;
    settings_.zoom.centerFraction = 0.5;
    settings_.zoom.secondsPerDivision = 0.2 * secondsPerDivision();
    settings_.zoomTimebaseIndex = nearestTimebaseIndex(settings_.zoom.secondsPerDivision);
    ++autoSetGeneration_;
    addNotification(NotificationSeverity::Info, "Autoset complete", true);
}

void ScopeModel::setSpectrumSpanIndex(int index)
{
    const int clamped = std::clamp(index, 0, static_cast<int>(kSimulationSpectrumSpansHz.size()) - 1);
    if(settings_.spectrumSpanIndex == clamped) {
        return;
    }
    auto previous = settings_;
    settings_.spectrumSpanIndex = clamped;
    commit(std::move(previous));
}

void ScopeModel::setSpectrumSpanHz(double hz)
{
    if(!std::isfinite(hz) || hz <= 0.0) {
        return;
    }
    int bestIdx = 0;
    double bestErr = std::numeric_limits<double>::infinity();
    for(std::size_t i = 0; i < kSimulationSpectrumSpansHz.size(); ++i) {
        const double err = std::abs(std::log(kSimulationSpectrumSpansHz[i] / hz));
        if(err < bestErr) {
            bestErr = err;
            bestIdx = static_cast<int>(i);
        }
    }
    setSpectrumSpanIndex(bestIdx);
}

void ScopeModel::setManualSampleRateIndex(std::uint8_t index)
{
    const auto clamped = static_cast<std::uint8_t>(
        std::min<std::size_t>(index, kManualSampleRateOptionsHz.size() - 1U));
    if(settings_.manualSampleRateIndex == clamped) {
        return;
    }
    auto previous = settings_;
    settings_.manualSampleRateIndex = clamped;
    commit(std::move(previous));
}

void ScopeModel::setManualSampleRateHz(double hz)
{
    if(!std::isfinite(hz) || hz <= 0.0) {
        setManualSampleRateIndex(0U);
        return;
    }
    std::uint8_t bestIdx = 1U;
    double bestErr = std::numeric_limits<double>::infinity();
    for(std::size_t i = 1U; i < kManualSampleRateOptionsHz.size(); ++i) {
        const double err = std::abs(std::log(kManualSampleRateOptionsHz[i] / hz));
        if(err < bestErr) {
            bestErr = err;
            bestIdx = static_cast<std::uint8_t>(i);
        }
    }
    setManualSampleRateIndex(bestIdx);
}

void ScopeModel::setChannelOffsetVolts(std::size_t ch, double volts)
{
    if(ch >= kChannelCount || !std::isfinite(volts)) {
        return;
    }
    auto previous = settings_;
    settings_.channels[ch].offsetVolts = std::clamp(volts, -50.0, 50.0);
    commit(std::move(previous));
}

bool ScopeModel::isChinese() const
{
    const auto lang = settings_.language.view();
    return lang == "Chinese" || lang == "zh" || lang == "ZH" || lang == u8"\u4E2D\u6587";
}

void ScopeModel::setLanguage(std::string_view language)
{
    const std::string_view normalized =
        (language == "Chinese" || language == "zh" || language == "ZH" || language == u8"\u4E2D\u6587")
            ? std::string_view("Chinese")
            : std::string_view("English");
    if(settings_.language.view() == normalized) {
        return;
    }
    auto previous = settings_;
    settings_.language = normalized;
    commit(std::move(previous));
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
        if(settings_.measurementSource == kChannelCount) {
            settings_.measurementSource = 0;
        }
        if(settings_.cursorTrackChannel == kChannelCount) {
            settings_.cursorTrackChannel = 0;
        }
        if(refSource_ >= kChannelCount) {
            refSource_ = 0U;
        }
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

} // namespace freescope
