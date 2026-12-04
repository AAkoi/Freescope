#include "scope_model_internal.hpp"

#include "scope_format.hpp"

#include <cmath>
#include <cstdio>
#include <ctime>

namespace freescope {

using namespace scope_model_internal;

namespace {

constexpr double kSimulationRecordLength = 2500;
constexpr std::string_view kSimulationBandwidth20MHz = "20 MHz";
constexpr std::string_view kSimulationBandwidth200MHz = "200 MHz";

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
            const double omega = kTau * mathReferenceFrequencyHz(mathSourceA());
            const double vPerSec = static_cast<double>(divisionsFromCenter) * scaleA * std::max(omega, 1.0);
            if(std::fabs(vPerSec) >= 1e6) label.format("%.2g MV/s", vPerSec / 1e6);
            else if(std::fabs(vPerSec) >= 1e3) label.format("%.2g kV/s", vPerSec / 1e3);
            else label.format("%.2g V/s", vPerSec);
        } else if(mathOperation() == MathOperation::Integrate) {
            const double omega = kTau * mathReferenceFrequencyHz(mathSourceA());
            const double vSec = static_cast<double>(divisionsFromCenter) * scaleA / std::max(omega, 1.0);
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

FixedString<63> ScopeModel::horizontalTickLabelFor(std::size_t ch, int tick) const
{
    return format::time(screenTimeForChannel(ch, static_cast<double>(tick) / kHorizontalDivisions));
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
    const double screenSpan = std::max(1e-12, static_cast<double>(kHorizontalDivisions) * secondsPerDivision());
    const double fs = effectiveSampleRateHz();
    state.sampleRate = format::sampleRate(fs);
    if(externalCaptureActive_ && externalCapture_.channelCount != 0U) {
        const auto& capture = externalCapture_.channels[0];
        const double nominalPts = (capture.sampleCount == 4096U) ? 4000.0 :
                                  (capture.sampleCount == 65536U ? 64000.0 :
                                  (capture.sampleCount == 1048576U ? 1000000.0 :
                                  static_cast<double>(capture.sampleCount)));
        state.recordLength = format::recordLength(nominalPts);
    }
    else {
        const std::size_t targetPts = targetRecordLength();
        const double nominalCap = (targetPts == 4096U) ? 4000.0 :
                                  (targetPts == 65536U ? 64000.0 :
                                  (targetPts == 1048576U ? 1000000.0 : static_cast<double>(targetPts)));
        const double actualPts = std::min(nominalCap, std::max(10.0, std::round(fs * screenSpan)));
        state.recordLength = format::recordLength(actualPts);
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
            if(menuOpen_ && (page_ == MenuPage::Measurement || page_ == MenuPage::Acquisition)) {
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
        else if(mathOperation() == MathOperation::Differentiate) {
            const double scaleA = channels()[mathSourceA()].voltsPerDivision *
                                  probeRatioScale(channels()[mathSourceA()].probeRatioIndex);
            const double vPerSec = scaleA * std::max(kTau * mathReferenceFrequencyHz(mathSourceA()), 1.0);
            if(vPerSec >= 1e6) mathCard.scale.format("%.2g MV/s/", vPerSec / 1e6);
            else if(vPerSec >= 1e3) mathCard.scale.format("%.2g kV/s/", vPerSec / 1e3);
            else mathCard.scale.format("%.2g V/s/", vPerSec);
            mathCard.offset = "0 V/s";
        }
        else if(mathOperation() == MathOperation::Integrate) {
            const double scaleA = channels()[mathSourceA()].voltsPerDivision *
                                  probeRatioScale(channels()[mathSourceA()].probeRatioIndex);
            const double vSec = scaleA / std::max(kTau * mathReferenceFrequencyHz(mathSourceA()), 1.0);
            if(vSec >= 1e-3) mathCard.scale.format("%.2g mVs/", vSec * 1e3);
            else if(vSec >= 1e-6) mathCard.scale.format("%.2g uVs/", vSec * 1e6);
            else mathCard.scale.format("%.2g nVs/", vSec * 1e9);
            mathCard.offset = "0 Vs";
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
    Text16 refLabel("Ref");
    if(refValid_) {
        if(refChannel_ >= kChannelCount) refLabel = "Ref M1";
        else refLabel.format("Ref C%u", static_cast<unsigned>(refChannel_ + 1U));
    }
    activatorsCache_.push_back({refLabel, !refValid_, refEnabled()});
    activatorsCache_.push_back({"Spec", true, spectrumEnabled()});
    dialogCache_ = buildDialog(nullptr);
    navItemsCache_.clear();
    for(const auto& entry : kPages) {
        NavItemState item;
        item.label = entry.second;
        item.page = static_cast<int>(entry.first);
        item.selected = page_ == entry.first;
        item.enabled = true;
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

void ScopeModel::selectPage(MenuPage page)
{
    if(pageName(page).empty()) {
        return;
    }
    if(page_ != page) {
        page_ = page;
        section_ = 0;
        activeTile_ = 0;
    }
    menuOpen_ = true;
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
                if(!isUnifiedTimebaseMode()) {
                    syncUnifiedTimebaseIfNeeded();
                    /* Keep channel selection lightweight without creating a spurious Undo entry. */
                    previous.timebaseIndex = settings_.timebaseIndex;
                    previous.zoom = settings_.zoom;
                    previous.zoomTimebaseIndex = settings_.zoomTimebaseIndex;
                }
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
                syncUnifiedTimebaseIfNeeded();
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
            refSource_ = 0;
            channelLabelPosX_ = {{180U, 180U, 180U, 180U}};
            channelLabelPosY_ = {{120U, 240U, 360U, 480U}};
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

void ScopeModel::toggleChannel(std::size_t ch)
{
    settings_.channels[ch].enabled = !channels()[ch].enabled;
    selectedChannel_ = ch;
    reflowDiagrams(ch);
    syncUnifiedTimebaseIfNeeded();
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
    syncUnifiedTimebaseIfNeeded();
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
    syncUnifiedTimebaseIfNeeded();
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
        std::size_t targetPrimary = kChannelCount;
        for(std::size_t c = 0; c < kChannelCount; ++c) {
            if((masks[targetDiagram] & (1U << c)) != 0U) {
                targetPrimary = c;
                break;
            }
        }
        masks[targetDiagram] |= bit;
        if(ch < kChannelCount && targetPrimary < kChannelCount) {
            settings_.channelTimebaseIndex[ch] = settings_.channelTimebaseIndex[targetPrimary];
        }
    }
    else {
        const bool before = zone == DropZone::Left || zone == DropZone::Above;
        masks.insert(masks.begin() + targetDiagram + (before ? 0 : 1), bit);
    }
    masks.erase(std::remove(masks.begin(), masks.end(), 0U), masks.end());
    settings_.diagramArrangements[activeDiagramSet()] = DiagramArrangement::Manual;
    syncUnifiedTimebaseIfNeeded();
    commit(std::move(previous));
}

} // namespace freescope
