#include "scope_model.hpp"
#include "scope_model_internal.hpp"

#include "scope_format.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <charconv>
#include <limits>

namespace freescope {
namespace {

constexpr std::array<std::string_view, 4> kProbeRatios{"1X", "10X", "100X", "1000X"};
constexpr std::array<std::string_view, 3> kReferences{"Left", "Center", "Right"};
constexpr std::array<std::string_view, 7> kWindows{
    "Hann", "Hamming", "Rectangular", "Blackman", "Blackman-Harris", "FlatTop", "Kaiser"
};
constexpr std::array<std::string_view, 3> kSpectrumFftSizeNames{"1024 pts", "4096 pts", "16384 pts"};
constexpr std::array<std::string_view, 4> kSpectrumAvgModeNames{"Off", "RMS", "Max Hold", "Min Hold"};
constexpr std::array<std::string_view, 4> kMeasurementNames{"Frequency", "Peak-to-peak", "RMS", "Mean"};
constexpr std::array<std::string_view, 5> kAcquisitionModeNames{
    "Sample", "Peak Detect", "High Res", "Average", "Envelope"
};
constexpr std::array<std::string_view, 5> kTriggerTypeNames{
    "Edge", "Pulse width", "Runt", "Window", "Slew rate"
};
constexpr std::array<std::string_view, 5> kMemoryDepthNames{"Auto", "4 kpts", "64 kpts", "1 Mpts", "10 Mpts"};
constexpr std::array<std::string_view, 12> kSampleRateNames{
    "Auto", "1 GSa/s", "500 MSa/s", "250 MSa/s", "100 MSa/s", "50 MSa/s",
    "25 MSa/s", "10 MSa/s", "5 MSa/s", "1 MSa/s", "500 kSa/s", "100 kSa/s",
};
constexpr std::array<std::string_view, 10> kMathOperationNames{
    "Add", "Subtract", "Multiply", "Invert", "FFT", "Divide", "Abs", "Sqrt", "d/dt", "Integrate"
};
constexpr std::array<std::string_view, 3> kPersistenceNames{"Off", "Short", "Infinite"};
constexpr std::array<double, kTimebaseCount> kDialogTimebases{
    20e-9, 50e-9, 100e-9, 200e-9, 500e-9, 1e-6,
    2e-6, 5e-6, 10e-6, 20e-6, 50e-6, 100e-6,
    200e-6, 500e-6, 1e-3, 2e-3, 5e-3, 10e-3,
    20e-3, 50e-3, 100e-3, 200e-3, 500e-3,
};
constexpr int kCaptureModeCount = 3;

int cycleIndex(int index, int steps, int count)
{
    return (index + steps % count + count) % count;
}

std::string_view onOff(bool on)
{
    return on ? "On" : "Off";
}

FixedString<63> numberText(unsigned long long value)
{
    FixedString<63> result;
    result.format("%llu", value);
    return result;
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

enum class ScopeModel::TileControl {
    None, ShowChannel, Scale, Offset, Position, Coupling, Termination, Invert, Label,
    Skew, Bandwidth, BandwidthLimit, ProbeRatio, ZeroOffset, Timebase, HorizontalPosition,
    Delay, Reference, TriggerSource, Slope, Level, Mode, Holdoff, Run, History,
    MeasureFrequency, MeasurePeakToPeak, MeasureRms, MeasureMean, AddMeasurement, ClearMeasurements,
    MeasurementItem0, MeasurementItem1, MeasurementItem2, MeasurementItem3,
    MeasurementItem4, MeasurementItem5, MeasurementItem6, MeasurementItem7,
    ShowCursor, CursorX1, CursorX2, CursorY1, CursorY2, ShowSpectrum, Span, Window,
    Language, Brightness, Save, Recall, PresetSlot, SaveRecallSlot0, SaveRecallSlot1,
    SaveRecallSlot2, AcquisitionMode, AverageCount,
    TriggerType, TriggerSlope, PulseCondition, PulseWidth, NoiseReject,
    MeasurementSource, MeasurementType, CursorTrack, CursorTrackSource,
    MathEnable, MathOperation, MathSourceA, MathSourceB, ZoomTimebase,
    DisplayIntensity, Persistence, GridIntensity, TraceStyle, Backlight, ClearPersistence,
    ZoomEnable, ZoomWindow, QuickAddRipple, QuickAddPwm, MemoryDepth, SampleRate,
    SpectrumFftSize, SpectrumAvgMode, ResetSpectrumAvg,
    TriggerUpperLevel, TriggerLowerLevel, XyMode, RefSource, RefEnable, CaptureRef, ClearRef,
    BusEnable, BusType, BusSource1, BusSource2, BusSource3, BusBaud, BusThreshold,
    BusDemo, BusSearchMode, BusSearchValue, BusSearchError, BusSearchNext,
    BusAuto, BusHysteresis, BusOrder, BusPolarity, BusSample, BusFormat, BusLinLength,
    StorageSavePng, StorageSavePdf, StorageSaveLocation, StorageRefresh,
    StorageSelectedFile, StorageCopy, StorageDelete,
};

DialogState ScopeModel::buildDialog(StaticVector<TileControl, kDialogTileCapacity>* controls) const
{
    using Control = TileControl;
    using Kind = TileKind;
    DialogState state;
    state.title = pageName(page_);
    const auto& channel = selectedChannel();

    const auto add = [&](Control control, std::string_view title, std::string_view value, Kind kind,
                         int column, int row, int span = 1, bool on = false, bool enabled = true) {
        DialogTile tile;
        tile.title = title;
        tile.value = value;
        tile.kind = kind;
        tile.on = on;
        tile.enabled = enabled;
        tile.column = column;
        tile.row = row;
        tile.columnSpan = span;
        state.tiles.push_back(tile);
        if(controls) {
            controls->push_back(control);
        }
    };
    const auto toggle = [&](Control control, std::string_view title, bool on, int column, int row) {
        add(control, title, onOff(on), Kind::Toggle, column, row, 1, on);
    };
    const auto info = [&](std::string_view title, std::string_view value, int row, int span = 1) {
        add(Control::None, title, value, Kind::Text, 0, row, span, false, false);
    };
    const auto action = [&](Control control, std::string_view title, int column, int row,
                            bool enabled = true) {
        add(control, title, "", Kind::Action, column, row, 1, false, enabled);
    };
    const auto mode = modeName(captureMode());
    const auto traceLabel = [](std::size_t source) {
        if(source == kChannelCount) {
            return Text8("M1");
        }
        return ScopeModel::channelLabel(source);
    };

    switch(page_) {
        case MenuPage::Vertical:
            state.sections.push_back("Setup");
            state.sections.push_back("Bandwidth");
            state.sections.push_back("Probe");
            state.sections.push_back("Probe Info");
            state.sections.push_back("Other");
            state.activeSection = section_;
            state.activeChannelTab = static_cast<int>(selectedChannelIndex());
            for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
                state.channelTabs.push_back(channelLabel(ch));
                state.channelTabEnabled.push_back(channels()[ch].enabled);
            }
            switch(section_) {
                case 0: {
                    static constexpr double kProbeMult[4] = {1.0, 10.0, 100.0, 1000.0};
                    const double probe = kProbeMult[std::clamp(channel.probeRatioIndex, 0, 3)];
                    FixedString<63> scale = format::voltage(channel.voltsPerDivision * probe);
                    scale.append("/div");
                    toggle(Control::ShowChannel, "Show channel", channel.enabled, 0, 0);
                    add(Control::Scale, "Vertical scale", scale, Kind::Value, 0, 1);
                    add(Control::Offset, "Offset", format::voltage(channel.offsetVolts * probe), Kind::Value, 1, 1);
                    add(Control::Position, "Position", format::divisions(channel.offsetDivisions), Kind::Value, 0, 2);
                    add(Control::Bandwidth, "Bandwidth", bandwidthLabel(channel.bandwidth), Kind::Dropdown, 1, 2);
                    add(Control::Coupling, "Coupling", couplingLabel(channel.coupling), Kind::Dropdown, 0, 3);
                    add(Control::Termination, "Termination",
                        channel.terminatedAtFiftyOhms ? u8"50 \u03A9" : u8"1 M\u03A9", Kind::Dropdown, 1, 3);
                    toggle(Control::Invert, "Invert channel", channel.invert, 0, 4);
                    add(Control::Label, "Label", channel.label, Kind::Text, 0, 5, 2);
                    add(Control::Skew, "Skew", format::time(channel.skewSeconds), Kind::Value, 0, 6);
                    break;
                }
                case 1:
                    add(Control::Bandwidth, "Bandwidth", bandwidthLabel(channel.bandwidth), Kind::Dropdown, 0, 0);
                    toggle(Control::BandwidthLimit, "Limit bandwidth", channel.bandwidthLimit, 0, 1);
                    break;
                case 2:
                    add(Control::ProbeRatio, "Attenuation", kProbeRatios[static_cast<std::size_t>(channel.probeRatioIndex)],
                        Kind::Dropdown, 0, 0);
                    break;
                case 3:
                    info("Probe", "Simulated input", 0, 2);
                    info("Attenuation", kProbeRatios[static_cast<std::size_t>(channel.probeRatioIndex)], 1);
                    break;
                case 4:
                    info("Input", channel.name, 0);
                    action(Control::ZeroOffset, "Zero offset", 0, 1);
                    break;
            }
            break;
        case MenuPage::Horizontal: {
            FixedString<63> timebase = format::time(secondsPerDivision());
            timebase.append("/div");
            add(Control::Timebase, "Timebase", timebase, Kind::Value, 0, 0);
            add(Control::HorizontalPosition, "Position", format::divisions(horizontalPositionDivisions()),
                Kind::Value, 1, 0);
            add(Control::Delay, "Delay", format::time(triggerDelaySeconds()), Kind::Value, 0, 1);
            add(Control::Reference, "Reference", kReferences[static_cast<std::size_t>(settings_.horizontalReference)],
                Kind::Dropdown, 1, 1);
            toggle(Control::ZoomEnable, "Zoom diagram", zoomState().active, 0, 2);
            FixedString<63> zoomWindow;
            zoomWindow.format("%.0f%% (Pos %.2f)", zoomState().widthFraction * 100.0, zoomState().centerFraction);
            add(Control::ZoomWindow, "Zoom window", zoomWindow, Kind::Value, 1, 2, 1, false, zoomState().active);
            FixedString<63> zoomTb = format::time(zoomSecondsPerDivision());
            zoomTb.append("/div");
            add(Control::ZoomTimebase, "Zoom timebase", zoomTb, Kind::Value, 0, 3,
                1, false, zoomState().active);
            toggle(Control::XyMode, "XY mode (C1/C2)", xyMode(), 1, 3);
            break;
        }
        case MenuPage::Trigger: {
            const bool timedMode = triggerType() == TriggerType::PulseWidth ||
                                   triggerType() == TriggerType::SlewRate;
            const bool dualLevelMode = triggerType() == TriggerType::Runt ||
                                       triggerType() == TriggerType::Window ||
                                       triggerType() == TriggerType::SlewRate;
            add(Control::TriggerSource, "Source", channelLabel(triggerSource()), Kind::Dropdown, 0, 0);
            add(Control::TriggerType, "Type", kTriggerTypeNames[static_cast<std::size_t>(triggerType())],
                Kind::Dropdown, 1, 0);
            add(Control::TriggerSlope, "Slope", triggerSlope() == TriggerSlope::Rising ? "Rising" :
                (triggerSlope() == TriggerSlope::Falling ? "Falling" : "Both"), Kind::Dropdown, 0, 1);
            add(Control::PulseCondition,
                triggerType() == TriggerType::SlewRate ? "Slew condition" : "Pulse condition",
                pulseCondition() == PulseCondition::Less ? "<" :
                (pulseCondition() == PulseCondition::Greater ? ">" : "="), Kind::Dropdown, 1, 1, 1, false, timedMode);
            add(Control::Level, "Level", format::voltage(triggerLevelVolts()), Kind::Value, 0, 2, 1, false, !dualLevelMode);
            add(Control::Mode, "Mode", mode, Kind::Dropdown, 1, 2);
            add(Control::PulseWidth,
                triggerType() == TriggerType::SlewRate ? "Delta time" : "Pulse width",
                format::time(pulseWidthSeconds()), Kind::Value, 0, 3, 1, false, timedMode);
            add(Control::Holdoff, "Holdoff", format::time(settings_.triggerHoldoff), Kind::Value, 1, 3);
            add(Control::TriggerUpperLevel, "Upper level", format::voltage(triggerUpperLevelVolts()),
                Kind::Value, 0, 4, 1, false, dualLevelMode);
            add(Control::TriggerLowerLevel, "Lower level", format::voltage(triggerLowerLevelVolts()),
                Kind::Value, 1, 4, 1, false, dualLevelMode);
            toggle(Control::NoiseReject, "Noise reject", triggerNoiseReject(), 0, 5);
            break;
        }
        case MenuPage::Acquisition: {
            add(Control::AcquisitionMode, "Acquisition mode",
                kAcquisitionModeNames[static_cast<std::size_t>(acquisitionMode())], Kind::Dropdown, 0, 0);
            toggle(Control::Run, "Run state", isRunning(), 1, 0);
            add(Control::AverageCount, "Average count", numberText(averageCount()), Kind::Value, 0, 1, 1, false,
                acquisitionMode() == AcquisitionMode::Average);
            add(Control::Mode, "Trigger mode", mode, Kind::Dropdown, 1, 1);
            add(Control::History, "History frame", numberText(historyIndex()), Kind::Value, 0, 2);
            add(Control::MemoryDepth, "Memory depth",
                kMemoryDepthNames[static_cast<std::size_t>(memoryDepth())], Kind::Dropdown, 1, 2);
            FixedString<63> srLabel;
            if(manualSampleRateIndex() == 0U) {
                srLabel = "Auto";
            }
            else {
                srLabel = format::sampleRate(effectiveSampleRateHz());
                if(manualSampleRateHz() > maxAdcSampleRateHz() * (1.0 + 1e-6)) {
                    srLabel.append(" (Max)");
                }
            }
            add(Control::SampleRate, "Sample rate", srLabel, Kind::Dropdown, 0, 3);
            FixedString<63> adcCap = format::sampleRate(effectiveSampleRateHz());
            adcCap.append(" / ");
            adcCap.append(format::sampleRate(maxAdcSampleRateHz()));
            add(Control::None, "Active / Max ADC", adcCap, Kind::Text, 1, 3, 1, false, false);
            break;
        }
        case MenuPage::Measurement: {
            constexpr std::array<Control, kMeasurementCapacity> itemControls{
                Control::MeasurementItem0, Control::MeasurementItem1, Control::MeasurementItem2,
                Control::MeasurementItem3, Control::MeasurementItem4, Control::MeasurementItem5,
                Control::MeasurementItem6, Control::MeasurementItem7,
            };
            add(Control::MeasurementSource, "Source", traceLabel(settings_.measurementSource), Kind::Dropdown, 0, 0);
            add(Control::MeasurementType, "Type", measurementTypeName(settings_.measurementType), Kind::Dropdown, 1, 0);
            action(Control::AddMeasurement, "Add measurement", 0, 1, !settings_.measurementResults.full());
            action(Control::ClearMeasurements, "Clear all", 1, 1,
                   !settings_.measurementResults.empty() || hasAnalysis(AnalysisKind::Measurement));
            action(Control::QuickAddRipple, "+ Vpp & RMS", 0, 2,
                   settings_.measurementResults.size() + 2 <= kMeasurementCapacity);
            action(Control::QuickAddPwm, "+ Freq / Rise / Duty", 1, 2,
                   settings_.measurementResults.size() + 3 <= kMeasurementCapacity);
            for(std::size_t i = 0; i < settings_.measurementResults.size() && i < kMeasurementCapacity; ++i) {
                const auto& result = settings_.measurementResults[i];
                Text32 itemTitle(traceLabel(result.source).view());
                itemTitle.append(" ");
                itemTitle.append(measurementTypeName(result.type));
                const auto value = result.valid ? formatMeasurementValue(result.type, result.current) : FixedString<63>("---");
                add(itemControls[i], itemTitle, value, Kind::MeasurementItem,
                    static_cast<int>(i % 2), 3 + static_cast<int>(i / 2), 1, false, true);
            }
            break;
        }
        case MenuPage::Cursor: {
            const double yDelta = cursorYVolts(1) - cursorYVolts(0);
            toggle(Control::ShowCursor, "Show cursor", cursorsEnabled(), 0, 0);
            add(Control::CursorX1, "X1", format::time(screenTime(cursorOneFraction())), Kind::Value, 0, 1);
            add(Control::CursorX2, "X2", format::time(screenTime(cursorTwoFraction())), Kind::Value, 1, 1);
            add(Control::CursorY1, "Y1", format::voltage(cursorYVolts(0)), Kind::Value, 0, 2, 1, false,
                !cursorTracksWaveform());
            add(Control::CursorY2, "Y2", format::voltage(cursorYVolts(1)), Kind::Value, 1, 2, 1, false,
                !cursorTracksWaveform());
            toggle(Control::CursorTrack, "Track waveform", cursorTracksWaveform(), 0, 3);
            add(Control::CursorTrackSource, "Track source", traceLabel(cursorTrackChannel()), Kind::Dropdown, 1, 3,
                1, false, cursorTracksWaveform());
            FixedString<63> delta = format::time(cursorDeltaSeconds());
            delta.append(" / ");
            delta.append(format::voltage(yDelta));
            info("Delta", delta, 4, 2);
            break;
        }
        case MenuPage::Spectrum:
            toggle(Control::ShowSpectrum, "Show spectrum", spectrumEnabled(), 0, 0);
            add(Control::SpectrumFftSize, "FFT points",
                kSpectrumFftSizeNames[static_cast<std::size_t>(spectrumFftSize())], Kind::Dropdown, 1, 0);
            add(Control::Span, "Span", format::frequency(spectrumSpanHz()), Kind::Value, 0, 1);
            add(Control::Window, "Window", kWindows[static_cast<std::size_t>(spectrumWindow())], Kind::Dropdown, 1, 1);
            add(Control::SpectrumAvgMode, "Averaging",
                kSpectrumAvgModeNames[static_cast<std::size_t>(spectrumAvgMode())], Kind::Dropdown, 0, 2);
            action(Control::ResetSpectrumAvg, "Reset average", 1, 2,
                   spectrumAvgMode() != SpectrumAvgMode::Off);
            info("RBW", format::frequency(spectrumRbwHz()), 3, 2);
            break;
        case MenuPage::Math: {
            const bool binaryMath = mathOperation() == MathOperation::Add ||
                                    mathOperation() == MathOperation::Subtract ||
                                    mathOperation() == MathOperation::Multiply ||
                                    mathOperation() == MathOperation::Divide;
            toggle(Control::MathEnable, "Show math", mathEnabled(), 0, 0);
            add(Control::MathOperation, "Operation", kMathOperationNames[static_cast<std::size_t>(mathOperation())],
                Kind::Dropdown, 1, 0);
            add(Control::MathSourceA, "Source A", channelLabel(mathSourceA()), Kind::Dropdown, 0, 1);
            add(Control::MathSourceB, "Source B", channelLabel(mathSourceB()), Kind::Dropdown, 1, 1, 1, false, binaryMath);
            FixedString<63> mathInfo;
            const auto chA = channelLabel(mathSourceA());
            const auto chB = channelLabel(mathSourceB());
            switch(mathOperation()) {
                case MathOperation::Add: mathInfo.format("%s + %s (V)", chA.c_str(), chB.c_str()); break;
                case MathOperation::Subtract: mathInfo.format("%s - %s (V)", chA.c_str(), chB.c_str()); break;
                case MathOperation::Multiply: mathInfo.format("%s * %s (V^2)", chA.c_str(), chB.c_str()); break;
                case MathOperation::Divide: mathInfo.format("%s / %s", chA.c_str(), chB.c_str()); break;
                case MathOperation::Invert: mathInfo.format("-%s (V)", chA.c_str()); break;
                case MathOperation::Abs: mathInfo.format("|%s| (V)", chA.c_str()); break;
                case MathOperation::Sqrt: mathInfo.format("sqrt(%s)", chA.c_str()); break;
                case MathOperation::Differentiate: mathInfo.format("d(%s)/dt (V/s)", chA.c_str()); break;
                case MathOperation::Integrate: mathInfo.format("Int(%s) dt (Vs)", chA.c_str()); break;
                case MathOperation::Fft:
                    mathInfo.format("%u-pt, RBW ", static_cast<unsigned>(spectrumFftPointCount()));
                    mathInfo.append(format::frequency(spectrumRbwHz()));
                    break;
            }
            info(mathOperation() == MathOperation::Fft ? "FFT" : "Formula", mathInfo, 2, 2);
            break;
        }
        case MenuPage::Bus: {
            const auto& bus = busConfig();
            using dsp::ProtocolKind;
            state.sections.push_back("Setup");
            state.sections.push_back("Timing");
            state.sections.push_back("Search");
            state.activeSection = section_;
            if(section_ == 0) {
                toggle(Control::BusEnable, "Decode", bus.enabled, 0, 0);
                add(Control::BusType, "Protocol", busProtocolName(bus.protocol), Kind::Dropdown, 1, 0);
                const bool clocked = bus.protocol == ProtocolKind::I2c || bus.protocol == ProtocolKind::Spi;
                add(Control::BusSource1, bus.protocol == ProtocolKind::Spi ? "Clock" :
                    bus.protocol == ProtocolKind::I2c ? "SDA" : "Source",
                    channelLabel(bus.sources[0]), Kind::Dropdown, 0, 1);
                if(clocked) add(Control::BusSource2, bus.protocol == ProtocolKind::I2c ? "SCL" : "MOSI",
                    channelLabel(bus.sources[1]), Kind::Dropdown, 1, 1);
                if(bus.protocol == ProtocolKind::Spi) add(Control::BusSource3, "Chip select",
                    bus.sourceCount >= 3u ? channelLabel(bus.sources[2]) : Text8("Off"), Kind::Dropdown, 0, 2);
                toggle(Control::BusDemo, "Demo signal", bus.demo, 1, 2);
                add(Control::BusFormat, "Display", bus.displayFormat == 0 ? "Hex" : "Decimal",
                    Kind::Dropdown, 0, 3);
            } else if(section_ == 1) {
                add(Control::BusBaud, "Bit rate", format::frequency(bus.baudRate), Kind::Value, 0, 0);
                const bool autoSupported = bus.protocol == ProtocolKind::Uart || bus.protocol == ProtocolKind::Lin;
                if(autoSupported) toggle(Control::BusAuto, "Auto baud", bus.autoBaud, 1, 0);
                add(Control::BusThreshold, "Threshold", format::voltage(static_cast<double>(bus.thresholdMv) * 1e-3),
                    Kind::Value, 0, 1);
                add(Control::BusHysteresis, "Hysteresis", format::voltage(static_cast<double>(bus.hysteresisMv) * 1e-3),
                    Kind::Value, 1, 1);
                const bool spi = bus.protocol == ProtocolKind::Spi;
                if(spi || bus.protocol == ProtocolKind::Uart) add(Control::BusOrder, "Bit order",
                    bus.bitOrder == dsp::BitOrder::LsbFirst ? "LSB first" : "MSB first", Kind::Dropdown, 0, 2);
                add(Control::BusPolarity, spi ? "SPI mode" : "Polarity", spi ? numberText(bus.polarity) :
                    FixedString<63>(bus.polarity == 0 ? "Normal" : "Inverted"), Kind::Dropdown, 1, 2);
                if(bus.protocol == ProtocolKind::Can || bus.protocol == ProtocolKind::Uart)
                    add(Control::BusSample, "Sample point", numberText(static_cast<unsigned>(std::lround(bus.samplePoint * 100.0f))),
                        Kind::Value, 0, 3);
                if(bus.protocol == ProtocolKind::Lin)
                    add(Control::BusLinLength, "Response bytes", numberText(bus.linLength), Kind::Value, 0, 3);
            } else {
                constexpr std::array<std::string_view, 3> filters{"Any", "Error", "Value or ID"};
                add(Control::BusSearchMode, "Filter", filters[static_cast<std::size_t>(bus.searchMode)],
                    Kind::Dropdown, 0, 0);
                FixedString<16> value;
                value.format("%X", static_cast<unsigned>(bus.searchValue));
                add(Control::BusSearchValue, "Hex value or ID", value.view(), Kind::Text, 1, 0, 1, false,
                    bus.searchMode == BusSearchMode::ValueOrId);
                action(Control::BusSearchError, "Search Error", 0, 1, bus.enabled && !busSearchActive());
                action(Control::BusSearchNext, "Next Match", 1, 1, bus.enabled && !busSearchActive());
                info("Status", busSearchActive() ? "Searching" : busSearchMatch() ? "Match found" :
                     busSearchExhausted_ ? "No more matches" : "Ready", 2, 2);
            }
            break;
        }
        case MenuPage::Settings: {
            FixedString<63> intensity;
            intensity.format("%d%%", displaySettings().intensity);
            FixedString<63> grid;
            grid.format("%d%%", displaySettings().gridIntensity);
            add(Control::DisplayIntensity, "Waveform intensity", intensity, Kind::Slider, 0, 0);
            state.tiles.back().valuePercent = displaySettings().intensity;
            add(Control::Persistence, "Persistence", kPersistenceNames[static_cast<std::size_t>(displaySettings().persistence)],
                Kind::Dropdown, 1, 0);
            add(Control::GridIntensity, "Grid intensity", grid, Kind::Slider, 0, 1);
            state.tiles.back().valuePercent = displaySettings().gridIntensity;
            add(Control::TraceStyle, "Trace style", displaySettings().traceStyle == TraceStyle::Dots ? "Dots" : "Vectors",
                Kind::Dropdown, 1, 1);
            action(Control::ClearPersistence, "Clear persistence", 0, 2,
                   displaySettings().persistence != PersistenceMode::Off);
            add(Control::Language, "Language", isChinese() ? u8"\u4E2D\u6587" : "English",
                Kind::Dropdown, 1, 2);
            break;
        }
        case MenuPage::SaveRecall: {
            state.sections.push_back("Slots");
            state.sections.push_back("Files");
            state.activeSection = section_ > 1 ? 0 : section_;
            if(state.activeSection == 0) {
                constexpr std::array<Control, kVisibleSettingsSlotCount> slotControls{
                    Control::SaveRecallSlot0, Control::SaveRecallSlot1, Control::SaveRecallSlot2,
                };
                for(std::size_t slotIndex = 0; slotIndex < kVisibleSettingsSlotCount; ++slotIndex) {
                    const int row = static_cast<int>(slotIndex);
                    FixedString<24> title;
                    title.format("Slot %u", static_cast<unsigned>(slotIndex + 1));
                    const auto& saved = savedSetups_[slotIndex];
                    FixedString<63> value("Empty");
                    if(saved) {
                        value.clear();
                        bool first = true;
                        for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
                            if(saved->channels[ch].enabled) {
                                if(!first) value.append(" ");
                                value.append(channelLabel(ch));
                                first = false;
                            }
                        }
                        if(first) value.append("No active channels");
                        value.append(" | ");
                        value.append(format::time(kDialogTimebases[static_cast<std::size_t>(saved->timebaseIndex)]));
                        value.append("/div");
                    }
                    add(slotControls[slotIndex], title, value, Kind::Slot, 0, row, 2,
                        saved.has_value());
                }
                const bool allowMathRef = mathEnabled() && mathOperation() != MathOperation::Fft;
                const std::size_t refSrc = std::min<std::size_t>(
                    refSource_, allowMathRef ? kChannelCount : (kChannelCount - 1U));
                add(Control::RefSource, "Ref source", traceLabel(refSrc), Kind::Dropdown, 0, 3);
                add(Control::RefEnable, "Show Ref", "", Kind::Toggle, 1, 3, 1, refEnabled(), refValid());
                FixedString<24> capLabel;
                capLabel.format("Capture Ref (%s)", traceLabel(refSrc).c_str());
                action(Control::CaptureRef, capLabel.view(), 0, 4, true);
                action(Control::ClearRef, "Clear Ref", 1, 4, refValid());
            } else {
                constexpr std::array<std::string_view, 3> kPolicyNames{"Auto (SD>Int)", "Internal", "SD only"};
                action(Control::StorageSavePng, "Save PNG", 0, 0, true);
                action(Control::StorageSavePdf, "Save PDF", 1, 0, true);
                add(Control::StorageSaveLocation, "Save location",
                    kPolicyNames[static_cast<std::size_t>(storageSavePolicy_)], Kind::Dropdown, 0, 1);
                action(Control::StorageRefresh, "Refresh files", 1, 1, true);
                FixedString<63> fileLabel("No files");
                if(storageFileCount_ > 0U && storageSelectedIndex_ < storageFileCount_) {
                    const auto& item = storageFiles_[storageSelectedIndex_];
                    fileLabel = item.path.view();
                }
                add(Control::StorageSelectedFile, "Files (int:/sd:)", fileLabel, Kind::Dropdown, 0, 2, 2,
                    false, storageFileCount_ > 0U);
                action(Control::StorageCopy, "Copy Int<->SD", 0, 3,
                       storageFileCount_ > 0U && storageSdOnline_);
                action(Control::StorageDelete, "Delete file", 1, 3, storageFileCount_ > 0U);
                FixedString<63> statusInfo;
                statusInfo.format("SD:%s | %u files | ",
                                  storageSdOnline_ ? "Online" : "Offline",
                                  static_cast<unsigned>(storageFileCount_));
                statusInfo.append(storageStatus_.view());
                info("Storage", statusInfo, 4, 2);
            }
            break;
        }
    }
    return state;
}

void ScopeModel::editTile(int index, int steps)
{
    if(!menuOpen_) {
        return;
    }
    using Control = TileControl;
    StaticVector<Control, kDialogTileCapacity> controls;
    const auto state = buildDialog(&controls);
    if(index < 0 || static_cast<std::size_t>(index) >= state.tiles.size() || !state.tiles[static_cast<std::size_t>(index)].enabled) {
        return;
    }
    activeTile_ = index;
    const auto kind = state.tiles[static_cast<std::size_t>(index)].kind;
    if(kind == TileKind::Text || ((kind == TileKind::Value || kind == TileKind::Slider) && steps == 0) ||
       (kind == TileKind::Action && steps != 0) || (kind == TileKind::Toggle && steps != 0 && steps % 2 == 0)) {
        return;
    }
    if(kind == TileKind::Dropdown && steps == 0) {
        steps = 1;
    }

    auto& channel = settings_.channels[selectedChannel_];
    const double delayStep = secondsPerDivision() * 0.1;
    const auto editTrigger = [this](TriggerType type, TriggerSlope slope, PulseCondition condition,
                                    double width, bool noiseReject) {
        if(!std::isfinite(width) || width <= 0.0) {
            return;
        }
        settings_.triggerType = type;
        settings_.triggerSlope = slope;
        settings_.triggerRising = slope != TriggerSlope::Falling;
        settings_.pulseCondition = condition;
        settings_.pulseWidthSeconds = std::clamp(width, 1e-9, 1.0);
        settings_.triggerNoiseReject = noiseReject;
    };
    const auto editMath = [this](bool enabled, MathOperation operation, std::size_t sourceA, std::size_t sourceB) {
        if(sourceA >= kChannelCount || sourceB >= kChannelCount ||
           (enabled && !settings_.mathEnabled && settings_.analysis.full())) {
            return;
        }
        const bool changedEnabled = enabled != settings_.mathEnabled;
        settings_.mathEnabled = enabled;
        settings_.mathOperation = operation;
        settings_.mathSourceA = sourceA;
        settings_.mathSourceB = sourceB;
        if(changedEnabled) {
            if(enabled) {
                settings_.analysis.push_back({AnalysisKind::Math, 0});
            }
            else {
                for(std::size_t item = 0; item < settings_.analysis.size(); ++item) {
                    if(settings_.analysis[item].kind == AnalysisKind::Math) {
                        settings_.analysis.erase(item);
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
        if((!enabled || operation == MathOperation::Fft) && refSource_ >= kChannelCount) {
            refSource_ = 0U;
        }
    };
    switch(controls[static_cast<std::size_t>(index)]) {
        case Control::ShowChannel: toggleChannel(selectedChannel_); break;
        case Control::Scale: stepScale(steps); break;
        case Control::Offset: channel.offsetVolts += channel.voltsPerDivision * 0.1 * steps; break;
        case Control::Position:
            channel.offsetDivisions = std::clamp(channel.offsetDivisions + 0.25 * steps, -3.5, 3.5);
            break;
        case Control::Coupling:
            channel.coupling = static_cast<Coupling>(cycleIndex(static_cast<int>(channel.coupling), steps, 3));
            channel.acCoupled = channel.coupling == Coupling::AC;
            break;
        case Control::Termination:
            if(steps % 2 != 0) {
                channel.terminatedAtFiftyOhms = !channel.terminatedAtFiftyOhms;
            }
            break;
        case Control::Invert: channel.invert = !channel.invert; break;
        case Control::Skew: channel.skewSeconds += delayStep * steps; break;
        case Control::Bandwidth:
            channel.bandwidth = static_cast<Bandwidth>(cycleIndex(static_cast<int>(channel.bandwidth), steps, 3));
            channel.bandwidthLimit = (channel.bandwidth != Bandwidth::Full);
            break;
        case Control::BandwidthLimit:
            channel.bandwidthLimit = !channel.bandwidthLimit;
            if(!channel.bandwidthLimit) {
                channel.bandwidth = Bandwidth::Full;
            }
            else if(channel.bandwidth == Bandwidth::Full) {
                channel.bandwidth = Bandwidth::Limit20MHz;
            }
            break;
        case Control::ProbeRatio:
            channel.probeRatioIndex = cycleIndex(channel.probeRatioIndex, steps, static_cast<int>(kProbeRatios.size()));
            break;
        case Control::ZeroOffset:
            channel.offsetVolts = 0.0;
            channel.offsetDivisions = 0.0;
            break;
        case Control::Timebase: stepTimebase(steps); break;
        case Control::HorizontalPosition:
            settings_.horizontalPosition = std::clamp(horizontalPositionDivisions() + 0.25 * steps, -5.0, 5.0);
            break;
        case Control::Delay: settings_.triggerDelay += delayStep * steps; break;
        case Control::Reference:
            settings_.horizontalReference = cycleIndex(settings_.horizontalReference, steps,
                                                       static_cast<int>(kReferences.size()));
            break;
        case Control::TriggerSource:
            settings_.triggerSource = static_cast<std::size_t>(
                cycleIndex(static_cast<int>(triggerSource()), steps, static_cast<int>(kChannelCount)));
            break;
        case Control::Slope:
            if(steps % 2 != 0) {
                settings_.triggerRising = !triggerRisingEdge();
            }
            break;
        case Control::Level: {
            static constexpr double kProbeMult[4] = {1.0, 10.0, 100.0, 1000.0};
            const auto& trigCh = channels()[triggerSource()];
            const double probe = kProbeMult[std::clamp(trigCh.probeRatioIndex, 0, 3)];
            const double effVdiv = trigCh.voltsPerDivision * probe;
            const double limit = std::max(2.0 * probe, effVdiv * 5.0);
            settings_.triggerLevel = std::clamp(
                triggerLevelVolts() + effVdiv * 0.1 * steps, -limit, limit);
            break;
        }
        case Control::Mode: {
            const auto captureMode = static_cast<CaptureMode>(
                cycleIndex(static_cast<int>(this->captureMode()), steps, kCaptureModeCount));
            if(captureMode != this->captureMode()) {
                setCaptureMode(captureMode);
            }
            break;
        }
        case Control::Holdoff: settings_.triggerHoldoff = std::max(0.0, settings_.triggerHoldoff + delayStep * steps); break;
        case Control::Run: toggleRunning(); break;
        case Control::History: changeHistory(steps); break;
        case Control::MeasureFrequency:
        case Control::MeasurePeakToPeak:
        case Control::MeasureRms:
        case Control::MeasureMean: {
            const auto measurement = static_cast<std::size_t>(
                static_cast<int>(controls[static_cast<std::size_t>(index)]) - static_cast<int>(Control::MeasureFrequency));
            settings_.measurementEnabled[measurement] = !measurementEnabled(measurement);
            break;
        }
        case Control::AddMeasurement:
            addMeasurementItem(settings_.measurementSource, settings_.measurementType);
            break;
        case Control::ClearMeasurements:
            clearMeasurementItems();
            break;
        case Control::QuickAddRipple:
            addMeasurementItem(settings_.measurementSource, MeasurementType::PeakToPeak);
            addMeasurementItem(settings_.measurementSource, MeasurementType::Rms);
            break;
        case Control::QuickAddPwm:
            addMeasurementItem(settings_.measurementSource, MeasurementType::Frequency);
            addMeasurementItem(settings_.measurementSource, MeasurementType::RiseTime);
            addMeasurementItem(settings_.measurementSource, MeasurementType::DutyCycle);
            break;
        case Control::MeasurementItem0:
        case Control::MeasurementItem1:
        case Control::MeasurementItem2:
        case Control::MeasurementItem3:
        case Control::MeasurementItem4:
        case Control::MeasurementItem5:
        case Control::MeasurementItem6:
        case Control::MeasurementItem7:
            if(steps < 0) {
                const auto itemIndex = static_cast<std::size_t>(
                    static_cast<int>(controls[static_cast<std::size_t>(index)]) -
                    static_cast<int>(Control::MeasurementItem0));
                removeMeasurementItem(itemIndex);
            }
            break;
        case Control::ShowCursor: toggleAnalysis(AnalysisKind::Cursors); break;
        case Control::CursorX1:
        case Control::CursorX2: {
            auto& cursor = settings_.cursorX[controls[static_cast<std::size_t>(index)] == Control::CursorX2 ? 1U : 0U];
            cursor = std::clamp(cursor + 0.01 * steps, 0.02, 0.98);
            break;
        }
        case Control::CursorY1:
        case Control::CursorY2: {
            auto& cursor = settings_.cursorY[controls[static_cast<std::size_t>(index)] == Control::CursorY2 ? 1U : 0U];
            cursor += channel.voltsPerDivision * 0.1 * steps;
            break;
        }
        case Control::ShowSpectrum: toggleAnalysis(AnalysisKind::Spectrum); break;
        case Control::SpectrumFftSize:
            settings_.spectrumFftSize = static_cast<SpectrumFftSize>(
                cycleIndex(static_cast<int>(spectrumFftSize()), steps, static_cast<int>(kSpectrumFftSizeNames.size())));
            break;
        case Control::Span: stepSpectrumSpan(steps); break;
        case Control::Window:
            settings_.spectrumWindow = static_cast<SpectrumWindow>(
                cycleIndex(static_cast<int>(spectrumWindow()), steps, static_cast<int>(kWindows.size())));
            break;
        case Control::SpectrumAvgMode:
            settings_.spectrumAvgMode = static_cast<SpectrumAvgMode>(
                cycleIndex(static_cast<int>(spectrumAvgMode()), steps, static_cast<int>(kSpectrumAvgModeNames.size())));
            break;
        case Control::ResetSpectrumAvg:
            ++spectrumAvgResetGen_;
            markRevisionChanged();
            addNotification(NotificationSeverity::Info, "Spectrum average reset", true);
            return;
        case Control::Brightness:
            settings_.brightness += std::clamp(steps, -settings_.brightness, 100 - settings_.brightness);
            break;
        case Control::Save:
            savedSetups_[static_cast<std::size_t>(settings_.presetSlot)] = settings_;
            addNotification(NotificationSeverity::Info, "Setup saved", true);
            break;
        case Control::Recall:
            if(savedSetups_[static_cast<std::size_t>(settings_.presetSlot)]) {
                settings_ = *savedSetups_[static_cast<std::size_t>(settings_.presetSlot)];
                syncUnifiedTimebaseIfNeeded();
                addNotification(NotificationSeverity::Info, "Setup recalled", true);
            }
            else {
                addNotification(NotificationSeverity::Warning, "Selected slot is empty", true);
            }
            break;
        case Control::SaveRecallSlot0:
        case Control::SaveRecallSlot1:
        case Control::SaveRecallSlot2: {
            const std::size_t slot = static_cast<std::size_t>(
                static_cast<int>(controls[static_cast<std::size_t>(index)]) -
                static_cast<int>(Control::SaveRecallSlot0));
            if(steps < 0) {
                savedSetups_[slot] = settings_;
                settings_.presetSlot = static_cast<int>(slot);
                addNotification(NotificationSeverity::Info, "Setup saved", true);
            }
            else if(savedSetups_[slot]) {
                settings_ = *savedSetups_[slot];
                settings_.presetSlot = static_cast<int>(slot);
                syncUnifiedTimebaseIfNeeded();
                addNotification(NotificationSeverity::Info, "Setup recalled", true);
            }
            else {
                addNotification(NotificationSeverity::Warning, "Selected slot is empty", true);
            }
            break;
        }
        case Control::PresetSlot:
            settings_.presetSlot = cycleIndex(settings_.presetSlot, steps,
                                               static_cast<int>(savedSetups_.size()));
            break;
        case Control::AcquisitionMode:
            settings_.acquisitionMode = static_cast<AcquisitionMode>(cycleIndex(
                static_cast<int>(acquisitionMode()), steps, static_cast<int>(kAcquisitionModeNames.size())));
            break;
        case Control::MemoryDepth:
            settings_.memoryDepth = static_cast<MemoryDepth>(cycleIndex(
                static_cast<int>(memoryDepth()), steps, static_cast<int>(kMemoryDepthNames.size())));
            break;
        case Control::SampleRate:
            settings_.manualSampleRateIndex = static_cast<std::uint8_t>(cycleIndex(
                static_cast<int>(settings_.manualSampleRateIndex), steps,
                static_cast<int>(kSampleRateNames.size())));
            break;
        case Control::AverageCount:
            settings_.averageCount = static_cast<std::size_t>(std::clamp(
                static_cast<int>(averageCount()) + steps, 2, 64));
            break;
        case Control::TriggerType:
            editTrigger(static_cast<TriggerType>(cycleIndex(static_cast<int>(triggerType()), steps,
                static_cast<int>(kTriggerTypeNames.size()))),
                triggerSlope(), pulseCondition(), pulseWidthSeconds(), triggerNoiseReject());
            break;
        case Control::TriggerUpperLevel: {
            static constexpr double kProbeScales[4] = {1.0, 10.0, 100.0, 1000.0};
            const auto& trigCh = channels()[triggerSource()];
            const double probe = kProbeScales[std::clamp(trigCh.probeRatioIndex, 0, 3)];
            const double step = trigCh.voltsPerDivision * probe * 0.1;
            const double limit = std::max(2.0 * probe, trigCh.voltsPerDivision * probe * 5.0);
            const double clampedLo = std::clamp(triggerLowerLevelVolts(), -limit, limit - 0.01);
            const double next = std::clamp(triggerUpperLevelVolts() + step * steps, clampedLo + 0.01, limit);
            settings_.triggerLowerLevel = static_cast<float>(clampedLo);
            settings_.triggerUpperLevel = static_cast<float>(next);
            break;
        }
        case Control::TriggerLowerLevel: {
            static constexpr double kProbeScales[4] = {1.0, 10.0, 100.0, 1000.0};
            const auto& trigCh = channels()[triggerSource()];
            const double probe = kProbeScales[std::clamp(trigCh.probeRatioIndex, 0, 3)];
            const double step = trigCh.voltsPerDivision * probe * 0.1;
            const double limit = std::max(2.0 * probe, trigCh.voltsPerDivision * probe * 5.0);
            const double clampedHi = std::clamp(triggerUpperLevelVolts(), -limit + 0.01, limit);
            const double next = std::clamp(triggerLowerLevelVolts() + step * steps, -limit, clampedHi - 0.01);
            settings_.triggerUpperLevel = static_cast<float>(clampedHi);
            settings_.triggerLowerLevel = static_cast<float>(next);
            break;
        }
        case Control::XyMode:
            settings_.xyMode = !settings_.xyMode;
            break;
        case Control::RefSource: {
            const bool allowMathRef = mathEnabled() && mathOperation() != MathOperation::Fft;
            const int count = static_cast<int>(kChannelCount + (allowMathRef ? 1U : 0U));
            refSource_ = static_cast<std::uint8_t>(cycleIndex(static_cast<int>(refSource_), steps, count));
            markRevisionChanged();
            return;
        }
        case Control::RefEnable:
            if(refValid()) {
                settings_.refEnabled = !settings_.refEnabled;
            }
            break;
        case Control::CaptureRef:
            captureRefWaveform(refSource_);
            return;
        case Control::ClearRef:
            clearRefWaveform();
            return;
        case Control::TriggerSlope:
            editTrigger(triggerType(), static_cast<TriggerSlope>(cycleIndex(
                static_cast<int>(triggerSlope()), steps, 3)), pulseCondition(), pulseWidthSeconds(), triggerNoiseReject());
            break;
        case Control::PulseCondition:
            editTrigger(triggerType(), triggerSlope(), static_cast<PulseCondition>(cycleIndex(
                static_cast<int>(pulseCondition()), steps, 3)), pulseWidthSeconds(), triggerNoiseReject());
            break;
        case Control::PulseWidth:
            editTrigger(triggerType(), triggerSlope(), pulseCondition(),
                pulseWidthSeconds() + secondsPerDivision() * 0.1 * steps, triggerNoiseReject());
            break;
        case Control::NoiseReject:
            editTrigger(triggerType(), triggerSlope(), pulseCondition(), pulseWidthSeconds(), !triggerNoiseReject());
            break;
        case Control::MeasurementSource:
            settings_.measurementSource = static_cast<std::size_t>(cycleIndex(
                static_cast<int>(settings_.measurementSource), steps,
                static_cast<int>(kChannelCount + (mathEnabled() ? 1U : 0U))));
            break;
        case Control::MeasurementType:
            settings_.measurementType = static_cast<MeasurementType>(cycleIndex(
                static_cast<int>(settings_.measurementType), steps, 12));
            break;
        case Control::CursorTrack: settings_.cursorTrackWaveform = !cursorTracksWaveform(); break;
        case Control::CursorTrackSource:
            settings_.cursorTrackChannel = static_cast<std::size_t>(cycleIndex(
                static_cast<int>(cursorTrackChannel()), steps,
                static_cast<int>(kChannelCount + (mathEnabled() ? 1U : 0U))));
            break;
        case Control::MathEnable: editMath(!mathEnabled(), mathOperation(), mathSourceA(), mathSourceB()); break;
        case Control::MathOperation:
            editMath(mathEnabled(), static_cast<MathOperation>(cycleIndex(
                static_cast<int>(mathOperation()), steps, static_cast<int>(kMathOperationNames.size()))),
                mathSourceA(), mathSourceB());
            break;
        case Control::MathSourceA:
            editMath(mathEnabled(), mathOperation(), static_cast<std::size_t>(cycleIndex(
                static_cast<int>(mathSourceA()), steps, static_cast<int>(kChannelCount))), mathSourceB());
            break;
        case Control::MathSourceB:
            editMath(mathEnabled(), mathOperation(), mathSourceA(), static_cast<std::size_t>(cycleIndex(
                static_cast<int>(mathSourceB()), steps, static_cast<int>(kChannelCount))));
            break;
        case Control::DisplayIntensity:
            settings_.display.intensity = std::clamp(settings_.display.intensity + steps, 0, 100);
            break;
        case Control::Persistence:
            settings_.display.persistence = static_cast<PersistenceMode>(cycleIndex(
                static_cast<int>(settings_.display.persistence), steps, static_cast<int>(kPersistenceNames.size())));
            break;
        case Control::GridIntensity:
            settings_.display.gridIntensity = std::clamp(settings_.display.gridIntensity + steps, 0, 100);
            break;
        case Control::TraceStyle:
            settings_.display.traceStyle = settings_.display.traceStyle == TraceStyle::Dots ? TraceStyle::Vectors : TraceStyle::Dots;
            break;
        case Control::Backlight:
            settings_.display.backlight = std::clamp(settings_.display.backlight + steps, 0, 100);
            break;
        case Control::ClearPersistence:
            clearPersistence();
            return;
        case Control::ZoomEnable:
            settings_.zoom.active = !settings_.zoom.active;
            break;
        case Control::ZoomWindow:
            settings_.zoom.widthFraction = std::clamp(zoomState().widthFraction + 0.01 * steps, 0.01, 1.0);
            settings_.zoom.centerFraction = std::clamp(zoomState().centerFraction,
                settings_.zoom.widthFraction * 0.5, 1.0 - settings_.zoom.widthFraction * 0.5);
            {
                const double desiredScale = settings_.zoom.widthFraction * secondsPerDivision();
                int nearestIndex = 0;
                double nearestError = std::numeric_limits<double>::infinity();
                for(std::size_t timebaseIndex = 0; timebaseIndex < kTimebaseCount; ++timebaseIndex) {
                    const double error = std::abs(std::log(kDialogTimebases[timebaseIndex] / desiredScale));
                    if(error < nearestError) {
                        nearestIndex = static_cast<int>(timebaseIndex);
                        nearestError = error;
                    }
                }
                settings_.zoomTimebaseIndex = nearestIndex;
            }
            settings_.zoom.secondsPerDivision = settings_.zoom.widthFraction * secondsPerDivision();
            break;
        case Control::ZoomTimebase:
            settings_.zoomTimebaseIndex = std::clamp(settings_.zoomTimebaseIndex + steps, 0,
                static_cast<int>(kTimebaseCount - 1));
            settings_.zoom.secondsPerDivision = kDialogTimebases[static_cast<std::size_t>(settings_.zoomTimebaseIndex)];
            settings_.zoom.widthFraction = std::clamp(settings_.zoom.secondsPerDivision / secondsPerDivision(), 0.01, 1.0);
            settings_.zoom.centerFraction = std::clamp(settings_.zoom.centerFraction,
                settings_.zoom.widthFraction * 0.5, 1.0 - settings_.zoom.widthFraction * 0.5);
            break;
        case Control::BusEnable: settings_.bus.enabled = !settings_.bus.enabled; break;
        case Control::BusDemo: {
            auto& bus = settings_.bus;
            bus.demo = !bus.demo;
            if(bus.demo) {
                bus.enabled = true;
                const auto capture = busDemoCapture();
                settings_.timebaseIndex = 0;
                const double duration = static_cast<double>(capture.channels[0].sampleCount) /
                    capture.channels[0].sampleRateHz;
                while(static_cast<std::size_t>(settings_.timebaseIndex + 1) < kDialogTimebases.size() &&
                      10.0 * kDialogTimebases[static_cast<std::size_t>(settings_.timebaseIndex)] < duration) {
                    ++settings_.timebaseIndex;
                }
                settings_.channelTimebaseIndex.fill(static_cast<std::int8_t>(settings_.timebaseIndex));
                settings_.horizontalPosition = 0.0;
                settings_.triggerDelay = 0.0;
                settings_.zoom.secondsPerDivision = settings_.zoom.widthFraction * secondsPerDivision();
                for(std::size_t role = 0; role < (bus.protocol == dsp::ProtocolKind::Spi ? bus.sourceCount :
                    bus.protocol == dsp::ProtocolKind::I2c ? 2u : 1u); ++role) {
                    const auto source = bus.sources[role];
                    if(!settings_.channels[source].enabled) toggleChannel(source);
                }
            }
            break;
        }
        case Control::BusType:
            setBusProtocol(static_cast<dsp::ProtocolKind>(cycleIndex(static_cast<int>(settings_.bus.protocol), steps, 5)));
            return;
        case Control::BusSource1:
        case Control::BusSource2: {
            auto& source = settings_.bus.sources[controls[static_cast<std::size_t>(index)] == Control::BusSource1 ? 0 : 1];
            source = static_cast<std::uint8_t>(cycleIndex(source, steps, 4));
            break;
        }
        case Control::BusSource3: {
            auto& bus = settings_.bus;
            const int selected = cycleIndex(bus.sourceCount >= 3 ? bus.sources[2] + 1 : 0, steps, 5);
            bus.sourceCount = selected == 0 ? 2 : 3;
            if(selected != 0) bus.sources[2] = static_cast<std::uint8_t>(selected - 1);
            break;
        }
        case Control::BusBaud:
            settings_.bus.baudRate = static_cast<std::uint32_t>(std::clamp(
                static_cast<double>(settings_.bus.baudRate) + 100.0 * steps, 1.0, 1e9));
            break;
        case Control::BusThreshold:
            settings_.bus.thresholdMv = std::clamp(settings_.bus.thresholdMv + 10.0f * static_cast<float>(steps),
                -1e6f, 1e6f);
            break;
        case Control::BusHysteresis:
            settings_.bus.hysteresisMv = std::clamp(settings_.bus.hysteresisMv + 5.0f * static_cast<float>(steps),
                0.001f, 1e6f);
            break;
        case Control::BusSample:
            settings_.bus.samplePoint = std::clamp(settings_.bus.samplePoint + 0.01f * static_cast<float>(steps),
                0.01f, 0.99f);
            break;
        case Control::BusLinLength:
            settings_.bus.linLength = static_cast<std::uint8_t>(std::clamp(settings_.bus.linLength + steps, 1, 8));
            break;
        case Control::BusAuto: settings_.bus.autoBaud = !settings_.bus.autoBaud; break;
        case Control::BusOrder:
            settings_.bus.bitOrder = static_cast<dsp::BitOrder>(cycleIndex(static_cast<int>(settings_.bus.bitOrder), steps, 2));
            break;
        case Control::BusPolarity:
            settings_.bus.polarity = static_cast<std::uint8_t>(cycleIndex(settings_.bus.polarity, steps,
                settings_.bus.protocol == dsp::ProtocolKind::Spi ? 4 : 2));
            break;
        case Control::BusFormat:
            settings_.bus.displayFormat = static_cast<std::uint8_t>(cycleIndex(settings_.bus.displayFormat, steps, 2));
            break;
        case Control::BusSearchMode:
            settings_.bus.searchMode = static_cast<BusSearchMode>(cycleIndex(
                static_cast<int>(settings_.bus.searchMode), steps, 3));
            break;
        case Control::BusSearchError: {
            auto bus = settings_.bus;
            bus.searchMode = BusSearchMode::Error;
            configureBus(bus);
            startBusSearch();
            return;
        }
        case Control::BusSearchNext:
            startBusSearch();
            break;
        case Control::BusSearchValue: break;
        case Control::StorageSavePng:
            requestStorageAction(StorageUiAction::SavePng);
            return;
        case Control::StorageSavePdf:
            requestStorageAction(StorageUiAction::SavePdf);
            return;
        case Control::StorageSaveLocation:
            setStorageSavePolicy(static_cast<StorageSavePolicy>(
                cycleIndex(static_cast<int>(storageSavePolicy_), steps, 3)));
            return;
        case Control::StorageRefresh:
            requestStorageAction(StorageUiAction::RefreshList);
            return;
        case Control::StorageSelectedFile:
            if(storageFileCount_ > 0U) {
                storageSelectedIndex_ = static_cast<std::size_t>(
                    cycleIndex(static_cast<int>(storageSelectedIndex_), steps, static_cast<int>(storageFileCount_)));
                markRevisionChanged();
            }
            return;
        case Control::StorageCopy:
            if(storageFileCount_ > 0U && storageSelectedIndex_ < storageFileCount_) {
                const auto& item = storageFiles_[storageSelectedIndex_];
                requestStorageAction(StorageUiAction::CopySelected,
                                     item.pathTruncated ? nullptr : item.path.c_str());
            }
            return;
        case Control::StorageDelete:
            if(storageFileCount_ > 0U && storageSelectedIndex_ < storageFileCount_) {
                const auto& item = storageFiles_[storageSelectedIndex_];
                requestStorageAction(StorageUiAction::DeleteSelected,
                                     item.pathTruncated ? nullptr : item.path.c_str());
            }
            return;
        case Control::Language:
            settings_.language = isChinese() ? "English" : "Chinese";
            break;
        case Control::None:
        case Control::Label:
            break;
    }
}

void ScopeModel::knobTurn(int steps)
{
    if(steps == 0) {
        return;
    }
    auto previous = settings_;
    if(menuOpen_) {
        editTile(activeTile_, steps);
    }
    else {
        stepScale(steps);
    }
    commit(std::move(previous));
}

void ScopeModel::setTileText(int index, std::string_view value)
{
    if(!menuOpen_) {
        return;
    }
    StaticVector<TileControl, kDialogTileCapacity> controls;
    buildDialog(&controls);
    if(index < 0 || static_cast<std::size_t>(index) >= controls.size()) {
        return;
    }
    auto previous = settings_;
    switch(controls[static_cast<std::size_t>(index)]) {
        case TileControl::Label: settings_.channels[selectedChannel_].label = scope_model_internal::sanitizeChannelLabel(value).view(); break;
        case TileControl::Language: settings_.language = value; break;
        case TileControl::BusSearchValue: {
            if(value.substr(0, 2) == "0x" || value.substr(0, 2) == "0X") value.remove_prefix(2);
            if(value.empty()) return;
            std::uint32_t parsed = 0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed, 16);
            if(result.ec != std::errc{} || result.ptr != value.data() + value.size()) return;
            settings_.bus.searchValue = parsed;
            break;
        }
        default: return;
    }
    commit(std::move(previous));
}

DropdownOptionList ScopeModel::dropdownOptions(int tileIndex) const
{
    DropdownOptionList list;
    if(!menuOpen_ || tileIndex < 0) {
        return list;
    }
    StaticVector<TileControl, kDialogTileCapacity> controls;
    const auto state = buildDialog(&controls);
    const auto idx = static_cast<std::size_t>(tileIndex);
    if(idx >= state.tiles.size() || !state.tiles[idx].enabled ||
       state.tiles[idx].kind != TileKind::Dropdown) {
        return list;
    }
    const auto push = [&](std::string_view label) {
        if(list.count < list.labels.size()) {
            list.labels[list.count++] = label;
        }
    };
    const auto& channel = selectedChannel();
    switch(controls[idx]) {
        case TileControl::Coupling:
            push("DC"); push("AC"); push("GND");
            list.selected = static_cast<int>(channel.coupling);
            break;
        case TileControl::Termination:
            push(u8"50 \u03A9"); push(u8"1 M\u03A9");
            list.selected = channel.terminatedAtFiftyOhms ? 0 : 1;
            break;
        case TileControl::Bandwidth:
            push("Full"); push("20 MHz"); push("200 MHz");
            list.selected = static_cast<int>(channel.bandwidth);
            break;
        case TileControl::ProbeRatio:
            for(const auto r : kProbeRatios) push(r);
            list.selected = channel.probeRatioIndex;
            break;
        case TileControl::Reference:
            for(const auto r : kReferences) push(r);
            list.selected = settings_.horizontalReference;
            break;
        case TileControl::TriggerSource:
            push("C1"); push("C2"); push("C3"); push("C4");
            list.selected = static_cast<int>(triggerSource());
            break;
        case TileControl::TriggerType:
            for(const auto t : kTriggerTypeNames) push(t);
            list.selected = static_cast<int>(triggerType());
            break;
        case TileControl::TriggerSlope:
            push("Rising"); push("Falling"); push("Both");
            list.selected = static_cast<int>(triggerSlope());
            break;
        case TileControl::PulseCondition:
            push("<"); push(">"); push("=");
            list.selected = static_cast<int>(pulseCondition());
            break;
        case TileControl::Mode:
            push("Auto"); push("Normal"); push("Single");
            list.selected = static_cast<int>(captureMode());
            break;
        case TileControl::AcquisitionMode:
            for(const auto name : kAcquisitionModeNames) push(name);
            list.selected = static_cast<int>(acquisitionMode());
            break;
        case TileControl::MeasurementSource:
            push("C1"); push("C2"); push("C3"); push("C4");
            if(mathEnabled()) push("M1");
            list.selected = static_cast<int>(settings_.measurementSource);
            break;
        case TileControl::MeasurementType:
            for(int i = 0; i < 12; ++i) push(measurementTypeName(static_cast<MeasurementType>(i)));
            list.selected = static_cast<int>(settings_.measurementType);
            break;
        case TileControl::CursorTrackSource:
            push("C1"); push("C2"); push("C3"); push("C4");
            if(mathEnabled()) push("M1");
            list.selected = static_cast<int>(cursorTrackChannel());
            break;
        case TileControl::Window:
            for(const auto w : kWindows) push(w);
            list.selected = static_cast<int>(spectrumWindow());
            break;
        case TileControl::SpectrumFftSize:
            for(const auto s : kSpectrumFftSizeNames) push(s);
            list.selected = static_cast<int>(spectrumFftSize());
            break;
        case TileControl::SpectrumAvgMode:
            for(const auto a : kSpectrumAvgModeNames) push(a);
            list.selected = static_cast<int>(spectrumAvgMode());
            break;
        case TileControl::MathOperation:
            for(const auto op : kMathOperationNames) push(op);
            list.selected = static_cast<int>(mathOperation());
            break;
        case TileControl::MathSourceA:
            push("C1"); push("C2"); push("C3"); push("C4");
            list.selected = static_cast<int>(mathSourceA());
            break;
        case TileControl::MathSourceB:
            push("C1"); push("C2"); push("C3"); push("C4");
            list.selected = static_cast<int>(mathSourceB());
            break;
        case TileControl::Persistence:
            for(const auto p : kPersistenceNames) push(p);
            list.selected = static_cast<int>(displaySettings().persistence);
            break;
        case TileControl::TraceStyle:
            push("Vectors"); push("Dots");
            list.selected = displaySettings().traceStyle == TraceStyle::Dots ? 1 : 0;
            break;
        case TileControl::BusType:
            for(std::size_t i = 0; i < 5; ++i) push(busProtocolName(static_cast<dsp::ProtocolKind>(i)));
            list.selected = static_cast<int>(settings_.bus.protocol);
            break;
        case TileControl::BusSource1:
        case TileControl::BusSource2:
        case TileControl::BusSource3: {
            const auto role = static_cast<std::size_t>(static_cast<int>(controls[idx]) -
                static_cast<int>(TileControl::BusSource1));
            if(role == 2) push("Off");
            push("C1"); push("C2"); push("C3"); push("C4");
            list.selected = role == 2 ? (settings_.bus.sourceCount >= 3 ? settings_.bus.sources[2] + 1 : 0) :
                settings_.bus.sources[role];
            break;
        }
        case TileControl::BusOrder:
            push("LSB first"); push("MSB first");
            list.selected = static_cast<int>(settings_.bus.bitOrder);
            break;
        case TileControl::BusPolarity:
            if(settings_.bus.protocol == dsp::ProtocolKind::Spi) {
                push("0"); push("1"); push("2"); push("3");
            } else {
                push("Normal"); push("Inverted");
            }
            list.selected = settings_.bus.polarity;
            break;
        case TileControl::BusFormat:
            push("Hex"); push("Decimal");
            list.selected = settings_.bus.displayFormat;
            break;
        case TileControl::BusSearchMode:
            push("Any"); push("Error"); push("Value or ID");
            list.selected = static_cast<int>(settings_.bus.searchMode);
            break;
        case TileControl::MemoryDepth:
            for(const auto m : kMemoryDepthNames) push(m);
            list.selected = static_cast<int>(memoryDepth());
            break;
        case TileControl::SampleRate:
            for(const auto s : kSampleRateNames) push(s);
            list.selected = static_cast<int>(manualSampleRateIndex());
            break;
        case TileControl::StorageSaveLocation:
            push("Auto (SD>Int)"); push("Internal"); push("SD only");
            list.selected = static_cast<int>(storageSavePolicy_);
            break;
        case TileControl::StorageSelectedFile:
            for(std::size_t i = 0; i < storageFileCount_; ++i) {
                push(storageFiles_[i].path.view());
            }
            list.selected = static_cast<int>(storageSelectedIndex_);
            break;
        case TileControl::RefSource: {
            const bool allowMathRef = mathEnabled() && mathOperation() != MathOperation::Fft;
            push("C1"); push("C2"); push("C3"); push("C4");
            if(allowMathRef) push("M1");
            list.selected = static_cast<int>(std::min<std::size_t>(
                refSource_, allowMathRef ? kChannelCount : (kChannelCount - 1U)));
            break;
        }
        case TileControl::Language:
            push("English");
            push(u8"\u4E2D\u6587");
            list.selected = isChinese() ? 1 : 0;
            break;
        default:
            break;
    }
    return list;
}

bool ScopeModel::selectDropdownOption(int tileIndex, int optionIndex)
{
    const auto opts = dropdownOptions(tileIndex);
    if(opts.count == 0 || optionIndex < 0 || static_cast<std::size_t>(optionIndex) >= opts.count) {
        return false;
    }
    const int delta = optionIndex - opts.selected;
    if(delta == 0) {
        activeTile_ = tileIndex;
        return true;
    }
    auto previous = settings_;
    editTile(tileIndex, delta);
    commit(std::move(previous));
    return true;
}

ValueUnitKind ScopeModel::tileUnitKind(int tileIndex) const
{
    StaticVector<TileControl, kDialogTileCapacity> controls;
    const DialogState state = buildDialog(&controls);
    if(tileIndex < 0 || static_cast<std::size_t>(tileIndex) >= controls.size() ||
       state.tiles[static_cast<std::size_t>(tileIndex)].kind != TileKind::Value) {
        return ValueUnitKind::None;
    }
    switch(controls[static_cast<std::size_t>(tileIndex)]) {
        case TileControl::BusBaud: return ValueUnitKind::Frequency;
        case TileControl::BusThreshold:
        case TileControl::BusHysteresis: return ValueUnitKind::Voltage;
        case TileControl::BusSample:
        case TileControl::BusLinLength: return ValueUnitKind::Integer;
        case TileControl::Scale:
        case TileControl::Offset:
        case TileControl::Level:
        case TileControl::TriggerUpperLevel:
        case TileControl::TriggerLowerLevel:
        case TileControl::CursorY1:
        case TileControl::CursorY2:
            return ValueUnitKind::Voltage;
        case TileControl::Timebase:
        case TileControl::ZoomTimebase:
        case TileControl::Skew:
        case TileControl::Delay:
        case TileControl::Holdoff:
        case TileControl::PulseWidth:
        case TileControl::CursorX1:
        case TileControl::CursorX2:
            return ValueUnitKind::Time;
        case TileControl::Position:
        case TileControl::HorizontalPosition:
            return ValueUnitKind::Divisions;
        case TileControl::Span:
            return ValueUnitKind::Frequency;
        case TileControl::Brightness:
        case TileControl::Backlight:
        case TileControl::ZoomWindow:
            return ValueUnitKind::Percent;
        case TileControl::AverageCount:
        case TileControl::History:
            return ValueUnitKind::Integer;
        default:
            return ValueUnitKind::None;
    }
}

bool ScopeModel::setTileNumericValue(int tileIndex, double siValue)
{
    if(!std::isfinite(siValue)) return false;
    StaticVector<TileControl, kDialogTileCapacity> controls;
    const DialogState state = buildDialog(&controls);
    if(tileIndex < 0 || static_cast<std::size_t>(tileIndex) >= controls.size() ||
       !state.tiles[static_cast<std::size_t>(tileIndex)].enabled ||
       state.tiles[static_cast<std::size_t>(tileIndex)].kind != TileKind::Value) {
        return false;
    }
    static constexpr double kProbeMult[4] = {1.0, 10.0, 100.0, 1000.0};
    auto previous = settings_;
    ChannelState& ch = settings_.channels[selectedChannel_];
    const double chProbe = kProbeMult[std::clamp(ch.probeRatioIndex, 0, 3)];
    switch(controls[static_cast<std::size_t>(tileIndex)]) {
        case TileControl::BusBaud:
            if(siValue < 1.0 || siValue > 1e9) return false;
            settings_.bus.baudRate = static_cast<std::uint32_t>(std::round(siValue));
            break;
        case TileControl::BusThreshold:
            if(std::abs(siValue) > 1000.0) return false;
            settings_.bus.thresholdMv = static_cast<float>(siValue * 1000.0);
            break;
        case TileControl::BusHysteresis:
            if(siValue < 1e-6 || siValue > 1000.0) return false;
            settings_.bus.hysteresisMv = static_cast<float>(siValue * 1000.0);
            break;
        case TileControl::BusSample:
            if(siValue < 1.0 || siValue > 99.0) return false;
            settings_.bus.samplePoint = static_cast<float>(siValue * 0.01);
            break;
        case TileControl::BusLinLength:
            if(siValue < 1.0 || siValue > 8.0 || std::floor(siValue) != siValue) return false;
            settings_.bus.linLength = static_cast<std::uint8_t>(siValue);
            break;
        case TileControl::Scale: {
            static constexpr double kScales[] = {0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0};
            const double rawV = std::max(1e-6, std::abs(siValue) / chProbe);
            int bestIdx = 0;
            double bestErr = std::abs(std::log(kScales[0] / rawV));
            for(int i = 1; i < 9; ++i) {
                const double err = std::abs(std::log(kScales[i] / rawV));
                if(err < bestErr) { bestErr = err; bestIdx = i; }
            }
            ch.scaleIndex = bestIdx;
            ch.voltsPerDivision = kScales[bestIdx];
            break;
        }
        case TileControl::Offset: {
            const double rawV = siValue / chProbe;
            const double limit = std::max(2.0, ch.voltsPerDivision * 5.0);
            ch.offsetVolts = std::clamp(rawV, -limit, limit);
            break;
        }
        case TileControl::Position:
            ch.offsetDivisions = std::clamp(siValue, -4.5, 4.5);
            break;
        case TileControl::Skew:
            ch.skewSeconds = std::clamp(siValue, -100e-9, 100e-9);
            break;
        case TileControl::Timebase: {
            const double target = std::max(1e-12, std::abs(siValue));
            int bestIdx = 0;
            double bestErr = std::abs(std::log(kDialogTimebases[0] / target));
            for(std::size_t i = 1; i < kDialogTimebases.size(); ++i) {
                const double err = std::abs(std::log(kDialogTimebases[i] / target));
                if(err < bestErr) { bestErr = err; bestIdx = static_cast<int>(i); }
            }
            settings_.timebaseIndex = bestIdx;
            if(isUnifiedTimebaseMode()) {
                settings_.channelTimebaseIndex.fill(static_cast<std::int8_t>(bestIdx));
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
                for(std::size_t c = 0; c < kChannelCount; ++c) {
                    if((paneMask & (1U << c)) != 0U) {
                        settings_.channelTimebaseIndex[c] = static_cast<std::int8_t>(bestIdx);
                    }
                }
            }
            const double zoomSec = std::clamp(
                settings_.zoom.widthFraction * kDialogTimebases[static_cast<std::size_t>(bestIdx)],
                kDialogTimebases[0], kDialogTimebases[static_cast<std::size_t>(bestIdx)]);
            settings_.zoom.secondsPerDivision = zoomSec;
            int bestZoomIdx = 0;
            double bestZoomErr = std::abs(std::log(kDialogTimebases[0] / zoomSec));
            for(std::size_t i = 1; i <= static_cast<std::size_t>(bestIdx) && i < kDialogTimebases.size(); ++i) {
                const double err = std::abs(std::log(kDialogTimebases[i] / zoomSec));
                if(err < bestZoomErr) { bestZoomErr = err; bestZoomIdx = static_cast<int>(i); }
            }
            settings_.zoomTimebaseIndex = bestZoomIdx;
            break;
        }
        case TileControl::HorizontalPosition:
            settings_.horizontalPosition = std::clamp(siValue, -5.0, 5.0);
            break;
        case TileControl::Delay:
            settings_.triggerDelay = std::clamp(siValue, -5.0, 5.0);
            break;
        case TileControl::TriggerUpperLevel: {
            const auto& trigCh = channels()[triggerSource()];
            const double probe = kProbeMult[std::clamp(trigCh.probeRatioIndex, 0, 3)];
            const double limit = std::max(2.0 * probe, trigCh.voltsPerDivision * probe * 5.0);
            const double clampedLo = std::clamp(triggerLowerLevelVolts(), -limit, limit - 0.01);
            settings_.triggerLowerLevel = static_cast<float>(clampedLo);
            settings_.triggerUpperLevel = static_cast<float>(std::clamp(siValue, clampedLo + 0.01, limit));
            break;
        }
        case TileControl::TriggerLowerLevel: {
            const auto& trigCh = channels()[triggerSource()];
            const double probe = kProbeMult[std::clamp(trigCh.probeRatioIndex, 0, 3)];
            const double limit = std::max(2.0 * probe, trigCh.voltsPerDivision * probe * 5.0);
            const double clampedHi = std::clamp(triggerUpperLevelVolts(), -limit + 0.01, limit);
            settings_.triggerUpperLevel = static_cast<float>(clampedHi);
            settings_.triggerLowerLevel = static_cast<float>(std::clamp(siValue, -limit, clampedHi - 0.01));
            break;
        }
        case TileControl::ZoomTimebase: {
            const double target = std::max(1e-12, std::abs(siValue));
            int bestIdx = 0;
            double bestErr = std::abs(std::log(kDialogTimebases[0] / target));
            for(std::size_t i = 1; i <= static_cast<std::size_t>(settings_.timebaseIndex) && i < kDialogTimebases.size(); ++i) {
                const double err = std::abs(std::log(kDialogTimebases[i] / target));
                if(err < bestErr) { bestErr = err; bestIdx = static_cast<int>(i); }
            }
            settings_.zoomTimebaseIndex = bestIdx;
            settings_.zoom.secondsPerDivision = kDialogTimebases[static_cast<std::size_t>(bestIdx)];
            settings_.zoom.widthFraction = std::clamp(
                settings_.zoom.secondsPerDivision / kDialogTimebases[static_cast<std::size_t>(settings_.timebaseIndex)],
                0.01, 1.0);
            break;
        }
        case TileControl::ZoomWindow: {
            const double frac = std::clamp(siValue / 100.0, 0.02, 1.0);
            settings_.zoom.widthFraction = frac;
            settings_.zoom.centerFraction = std::clamp(settings_.zoom.centerFraction, frac * 0.5, 1.0 - frac * 0.5);
            const double mainSec = kDialogTimebases[static_cast<std::size_t>(settings_.timebaseIndex)];
            const double zoomSec = std::clamp(frac * mainSec, kDialogTimebases[0], mainSec);
            settings_.zoom.secondsPerDivision = zoomSec;
            int bestZoomIdx = 0;
            double bestZoomErr = std::abs(std::log(kDialogTimebases[0] / zoomSec));
            for(std::size_t i = 1; i <= static_cast<std::size_t>(settings_.timebaseIndex) && i < kDialogTimebases.size(); ++i) {
                const double err = std::abs(std::log(kDialogTimebases[i] / zoomSec));
                if(err < bestZoomErr) { bestZoomErr = err; bestZoomIdx = static_cast<int>(i); }
            }
            settings_.zoomTimebaseIndex = bestZoomIdx;
            break;
        }
        case TileControl::Level: {
            const auto& trigCh = settings_.channels[triggerSource()];
            const double tProbe = kProbeMult[std::clamp(trigCh.probeRatioIndex, 0, 3)];
            const double limit = std::max(2.0 * tProbe, trigCh.voltsPerDivision * tProbe * 5.0);
            settings_.triggerLevel = std::clamp(siValue, -limit, limit);
            break;
        }
        case TileControl::Holdoff:
            settings_.triggerHoldoff = std::clamp(siValue, 0.0, 1.0);
            break;
        case TileControl::PulseWidth:
            settings_.pulseWidthSeconds = std::clamp(siValue, 1e-9, 1.0);
            break;
        case TileControl::CursorX1:
        case TileControl::CursorX2: {
            const double t0 = screenTime(0.0);
            const double span = screenTime(1.0) - t0;
            if(span > 0.0) {
                const int idx = controls[static_cast<std::size_t>(tileIndex)] == TileControl::CursorX1 ? 0 : 1;
                settings_.cursorX[static_cast<std::size_t>(idx)] = std::clamp((siValue - t0) / span, 0.02, 0.98);
            }
            break;
        }
        case TileControl::CursorY1:
        case TileControl::CursorY2: {
            const int idx = controls[static_cast<std::size_t>(tileIndex)] == TileControl::CursorY1 ? 0 : 1;
            const double limit = std::max(2.0 * chProbe, ch.voltsPerDivision * chProbe * 5.0);
            settings_.cursorY[static_cast<std::size_t>(idx)] = std::clamp(siValue, -limit, limit);
            break;
        }
        case TileControl::Span: {
            static constexpr double kSpans[] = {100e3, 200e3, 500e3, 1e6, 2e6, 5e6, 10e6, 25e6, 50e6, 125e6};
            const double target = std::max(1e3, std::abs(siValue));
            int bestIdx = 0;
            double bestErr = std::abs(std::log(kSpans[0] / target));
            for(std::size_t i = 1; i < std::size(kSpans); ++i) {
                const double err = std::abs(std::log(kSpans[i] / target));
                if(err < bestErr) { bestErr = err; bestIdx = static_cast<int>(i); }
            }
            settings_.spectrumSpanIndex = bestIdx;
            break;
        }
        case TileControl::Brightness:
            settings_.brightness = std::clamp(static_cast<int>(std::lround(siValue)), 20, 100);
            break;
        case TileControl::Backlight:
            settings_.display.backlight = std::clamp(static_cast<int>(std::lround(siValue)), 20, 100);
            break;
        case TileControl::AverageCount:
            settings_.averageCount = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(siValue)), 2, 64));
            break;
        case TileControl::History:
            if(!traces_.empty()) {
                const std::int64_t minIdx = static_cast<std::int64_t>(traces_.front().index);
                const std::int64_t maxIdx = static_cast<std::int64_t>(traces_.back().index);
                const std::int64_t targetIdx = std::clamp<std::int64_t>(
                    static_cast<std::int64_t>(std::llround(siValue)), minIdx, maxIdx);
                changeHistory(static_cast<int>(targetIdx - static_cast<std::int64_t>(historyIndex())));
            }
            break;
        default:
            return false;
    }
    commit(std::move(previous));
    return true;
}

} // namespace freescope
