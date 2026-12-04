#pragma once

#include "scope_ui_state.hpp"
#include "scope_limits.hpp"
#include "protocol_i2c.hpp"
#include "protocol_spi.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace freescope {

constexpr std::size_t kChannelCount = 4;
constexpr std::size_t kTraceCount = kChannelCount + 1;
constexpr std::size_t kFftSize = 1024;
constexpr std::size_t kFftMagnitudeBinCount = kFftSize / 2 + 1;
constexpr std::size_t kTimebaseCount = 23;

enum class ValueUnitKind { None, Voltage, Time, Divisions, Frequency, Percent, Integer };

enum class CaptureMode { Auto, Normal, Single };
enum class MenuPage { Vertical, Horizontal, Trigger, Acquisition, Measurement, Cursor,
                      Spectrum, SaveRecall, Settings, Math, Bus };
enum class Waveform { Sine, Square, Triangle, Pulse };
enum class Coupling { DC, AC, GND };
enum class Bandwidth { Full, Limit20MHz, Limit200MHz };
enum class AcquisitionMode { Sample, PeakDetect, HighRes, Average, Envelope };
enum class MemoryDepth : std::uint8_t { Auto, Pts4k, Pts64k, Pts1M, Pts10M };
enum class TriggerType { Edge, PulseWidth, Runt, Window, SlewRate };
enum class TriggerSlope { Rising, Falling, Both };
enum class PulseCondition { Less, Greater, Equal };
enum class MeasurementType { Frequency, Period, PeakToPeak, Maximum, Minimum, Amplitude, Rms, Mean,
                             RiseTime, FallTime, DutyCycle, PulseWidth };
enum class SpectrumWindow { Hann, Hamming, Rectangular, Blackman, BlackmanHarris, FlatTop, Kaiser };
enum class SpectrumFftSize : std::uint8_t { Pts1024, Pts4096, Pts16384 };
enum class SpectrumAvgMode : std::uint8_t { Off, Rms, MaxHold, MinHold };
enum class MathOperation { Add, Subtract, Multiply, Invert, Fft, Divide, Abs, Sqrt, Differentiate, Integrate };
enum class PersistenceMode { Off, Short, Infinite };
enum class TraceStyle { Dots, Vectors };

enum class BusSearchMode : std::uint8_t { Any, Error, ValueOrId };

struct BusConfig {
    bool enabled = false;
    freescope::dsp::ProtocolKind protocol = freescope::dsp::ProtocolKind::Uart;
    std::array<std::uint8_t, 3> sources{{0, 1, 2}};
    float thresholdMv = 0.0f;
    float hysteresisMv = 20.0f;
    std::uint32_t baudRate = 115200;
    bool autoBaud = false;
    freescope::dsp::BitOrder bitOrder = freescope::dsp::BitOrder::LsbFirst;
    std::uint8_t polarity = 0;
    float samplePoint = 0.5f;
    std::uint8_t displayFormat = 0;
    BusSearchMode searchMode = BusSearchMode::Any;
    std::uint32_t searchValue = 0;
    bool demo = false;
    std::uint8_t sourceCount = 2;
    std::uint8_t linLength = 8;

    bool operator==(const BusConfig& other) const;
    bool valid() const;
};

constexpr std::size_t kBusEventCapacity = 32;
constexpr std::size_t kBusEventPageSize = 4;
constexpr std::size_t kBusSearchSamplesPerTick = 65536;

std::string_view busProtocolName(dsp::ProtocolKind protocol);
Text32 busEventLabel(const dsp::ProtocolEvent& event, std::uint8_t displayFormat);
std::uint32_t busEventColor(const dsp::ProtocolEvent& event);

struct SpectrumAxis {
    double startHz = 0.0;
    double stepHz = 0.0;
    double referenceLevelDbV = 0.0;
    double decibelsPerDivision = 10.0;
};

struct MeasurementResult {
    std::size_t source = 0;
    MeasurementType type = MeasurementType::Frequency;
    double current = 0.0;
    double mean = 0.0;
    double minimum = 0.0;
    double maximum = 0.0;
    double standardDeviation = 0.0;
    std::uint64_t count = 0;
    bool valid = false;
    double sumSquaredDelta = 0.0;

    bool operator==(const MeasurementResult& other) const;
};

struct DisplaySettingsState {
    int intensity = 100;
    PersistenceMode persistence = PersistenceMode::Off;
    int gridIntensity = 50;
    TraceStyle traceStyle = TraceStyle::Vectors;
    int backlight = 100;

    bool operator==(const DisplaySettingsState& other) const;
};

struct TraceColor {
    std::uint8_t red;
    std::uint8_t green;
    std::uint8_t blue;
};

struct ChannelState {
    std::string_view name;
    TraceColor color;
    Waveform waveform;
    double voltsPerDivision;
    double offsetDivisions;
    double peakToPeakVolts;
    double frequencyHz;
    double phaseRadians;
    int scaleIndex;
    int probeRatioIndex;
    bool enabled;
    bool acCoupled;
    bool terminatedAtFiftyOhms;
    bool bandwidthLimit;
    double offsetVolts = 0.0;
    bool invert = false;
    Text64 label;
    double skewSeconds = 0.0;
    Coupling coupling = Coupling::DC;
    Bandwidth bandwidth = Bandwidth::Full;

    bool operator==(const ChannelState& other) const;
};

struct MeasurementValues {
    double frequencyHz;
    double peakToPeakVolts;
    double rmsVolts;
    double meanVolts;
};

struct StateLevelsSummary {
    double topVolts = 0.0;
    double baseVolts = 0.0;
    bool bimodal = false;
    bool valid = false;
};

/* Borrowed full-rate capture data. The samples use the simulator's Q8.8 ADC-code
   format and remain owned by the acquisition ring until the next ingest call. */
struct ExternalCaptureChannelView {
    const std::int16_t* samples = nullptr;
    const std::int16_t* maximumSamples = nullptr;
    std::size_t sampleCount = 0;
    std::int64_t firstSample = 0;
    double sampleRateHz = 0.0;
    double voltsPerCode = 0.0;
    double offsetVolts = 0.0;
    MeasurementValues measurements{};
    bool authoritativeMeasurements = false;
};

struct ExternalCaptureView {
    std::array<ExternalCaptureChannelView, kChannelCount> channels{};
    std::size_t channelCount = 0;
    double triggerTimeSeconds = 0.0;
    std::uint64_t revision = 0;
    std::size_t rollSampleOffset = 0;
    double adcSampleRateHz = 0.0;
    bool preProcessedAc = false;
};

enum class UiAction {
    RunStop, AutoSetup, Single, Force,
    SelectChannel, ToggleChannel, SelectPage, SelectSection, ToggleMenu, CloseMenu,
    TileActivate, Toolbar, SelectDiagramSet, AddDiagramSet, CloseDiagramSet,
};

class ScopeModel {
public:
    ScopeModel();

    const std::array<ChannelState, kChannelCount>& channels() const;
    const ChannelState& selectedChannel() const;
    std::size_t selectedChannelIndex() const;
    MenuPage page() const;
    CaptureMode captureMode() const;
    bool isRunning() const;
    std::size_t triggerSource() const;
    bool triggerRisingEdge() const;
    double triggerLevelVolts() const;
    double triggerUpperLevelVolts() const;
    double triggerLowerLevelVolts() const;
    double triggerDelaySeconds() const;
    double secondsPerDivision() const;
    bool isUnifiedTimebaseMode() const;
    bool hasMixedTimebases() const;
    int channelTimebaseIndex(std::size_t ch) const;
    double channelSecondsPerDivision(std::size_t ch) const;
    double horizontalPositionDivisions() const;
    std::uint16_t channelLabelPosX(std::size_t ch) const;
    std::uint16_t channelLabelPosY(std::size_t ch) const;
    bool xyMode() const;
    bool rollModeActive() const;
    struct RefScreenSpan {
        bool visible = false;
        bool peakMode = false;
        double x0Fraction = 0.0;
        double x1Fraction = 1.0;
        double coveredSamples = 0.0;
    };
    struct RefWaveformExport {
        static constexpr std::size_t kExportSamples = 128;
        bool valid = false;
        std::uint8_t channel = 0;
        bool peakMode = false;
        bool capturedInverted = false;
        double voltageScale = 1.0;
        double startTime = -5.0e-6;
        double spanSeconds = 10.0e-6;
        float voltsPerDiv = 0.2f;
        float secPerDiv = 1.0e-6f;
        std::array<std::int16_t, kExportSamples> samples{};
    };

    bool refEnabled() const;
    bool refValid() const;
    std::size_t refChannel() const { return refChannel_; }
    std::size_t refSource() const { return refSource_; }
    double refSecondsPerDivision() const { return static_cast<double>(refSecPerDiv_); }
    double refVoltsPerDivision() const { return static_cast<double>(refVoltsPerDiv_); }
    bool refPeakMode() const { return refPeakMode_; }
    double maxAdcSampleRateHz() const;
    double effectiveSampleRateHz() const;
    std::uint8_t manualSampleRateIndex() const { return settings_.manualSampleRateIndex; }
    double manualSampleRateHz() const;
    void setManualSampleRateIndex(std::uint8_t index);
    void setManualSampleRateHz(double hz);
    std::uint32_t autoSetGeneration() const { return autoSetGeneration_; }
    std::string_view language() const { return settings_.language.view(); }
    bool isChinese() const;
    RefScreenSpan refScreenSpan() const;
    bool sampleRefScreenRange(double screenFrac0, double screenFrac1,
                              double& outLoDiv, double& outHiDiv) const;
    double sampleRefDivisions(double fraction) const;
    bool cursorsEnabled() const;
    double cursorOneFraction() const;
    double cursorTwoFraction() const;
    double cursorYVolts(int which) const;
    bool spectrumEnabled() const;
    double spectrumSpanHz() const;
    int spectrumSpanIndex() const { return settings_.spectrumSpanIndex; }
    void setSpectrumSpanIndex(int index);
    void setSpectrumSpanHz(double hz);
    SpectrumWindow spectrumWindow() const;
    SpectrumFftSize spectrumFftSize() const;
    std::size_t spectrumFftPointCount() const;
    SpectrumAvgMode spectrumAvgMode() const;
    std::uint32_t spectrumAvgResetGen() const { return spectrumAvgResetGen_; }
    double spectrumRbwHz() const;
    std::uint64_t historyIndex() const;
    MeasurementValues measurements() const;
    bool measurementEnabled(std::size_t index) const;
    AcquisitionMode acquisitionMode() const;
    MemoryDepth memoryDepth() const;
    std::size_t targetRecordLength() const;
    std::size_t averageCount() const;
    TriggerType triggerType() const;
    TriggerSlope triggerSlope() const;
    PulseCondition pulseCondition() const;
    double pulseWidthSeconds() const;
    bool triggerNoiseReject() const;
    const StaticVector<MeasurementResult, kMeasurementCapacity>& measurementResults() const;
    bool cursorTracksWaveform() const;
    std::size_t cursorTrackChannel() const;
    bool mathEnabled() const;
    MathOperation mathOperation() const;
    std::size_t mathSourceA() const;
    std::size_t mathSourceB() const;
    double zoomSecondsPerDivision() const;
    double zoomScreenTime(double fraction) const;
    const DisplaySettingsState& displaySettings() const;
    const BusConfig& busConfig() const;
    const std::array<freescope::dsp::ProtocolEvent, kBusEventCapacity>& busEvents() const;
    std::size_t busEventCount() const;
    std::size_t busEventPage() const;
    bool configureBus(const BusConfig& config);
    void setBusProtocol(dsp::ProtocolKind protocol);
    void setBusEventPage(std::size_t page);
    std::size_t busEventPageCount() const;
    double busEventTime(dsp::SampleIndex sample) const;
    bool busSearchActive() const { return busSearch_.active; }
    bool busSearchExhausted() const { return busSearchExhausted_; }
    std::size_t busSearchPosition() const { return busSearch_.next; }
    const std::optional<dsp::ProtocolEvent>& busSearchMatch() const { return busSearchMatch_; }
    bool startBusSearch();
    void tickBus();
    ExternalCaptureView busDemoCapture() const;

    double screenTime(double fraction) const;
    double screenTimeForChannel(std::size_t ch, double fraction) const;
    double sampleVoltage(std::size_t ch, double t) const;
    bool sampleExternalVoltageRange(std::size_t ch, double t0, double t1,
                                    double& outMinVolts, double& outMaxVolts) const;
    double mathReferenceFrequencyHz(std::size_t srcCh) const;
    double displayDivisions(std::size_t ch, double volts) const;
    FixedString<63> verticalTickLabel(std::size_t ch, int divisionsFromCenter) const;
    FixedString<63> horizontalTickLabel(int tick) const;
    FixedString<63> horizontalTickLabelFor(std::size_t ch, int tick) const;

    const StatusHeaderState& statusHeader() const;
    const StaticVector<NotificationItem, kNotificationCapacity>& notifications() const;
    std::size_t unreadNotificationCount() const;
    const ToastState& toastState() const;
    const std::array<SaveRecallSlotState, kVisibleSettingsSlotCount>& saveRecallSlots() const;
    ToolbarItemState toolbarState(ToolbarCommand command) const;
    const StaticVector<SignalCardState, kTraceCount>& signalCards() const;
    const StaticVector<ActivatorState, kActivatorCapacity>& activators() const;
    const StaticVector<DiagramSetState, kDiagramSetCapacity>& diagramSets() const;
    std::size_t activeDiagramSet() const;
    const DialogState& dialog() const;
    int activeTile() const { return activeTile_; }
    DropdownOptionList dropdownOptions(int tileIndex) const;
    bool selectDropdownOption(int tileIndex, int optionIndex);
    const StaticVector<NavItemState, kNavItemCapacity>& navItems() const;
    bool menuOpen() const;
    /* Bumped on every user-visible state change (not by the clock or live animation). */
    std::uint64_t revision() const { return revision_; }
    std::uint64_t busDataRevision() const { return busDataRevision_; }
    std::uint64_t statusHeaderRevision() const { return statusHeaderRevision_; }
    /* Bumped whenever a new waveform frame may have been produced. */
    std::uint64_t waveformRevision() const { return waveformRevision_; }
    const ExternalCaptureView* externalCapture() const
    {
        return externalCaptureActive_ ? &externalCapture_ : nullptr;
    }
    const ResultTableState& resultTable() const;
    bool resultTableVisible() const;
    const ZoomState& zoomState() const;
    bool fftMagnitudes(double* bins, std::size_t capacity, SpectrumAxis& axis) const;

    void dispatch(UiAction action, int index = 0, int direction = 0);
    void advance(double elapsedSeconds);
    void setFixedClock(int year, int month, int day, int hour, int minute, int second);
    void advanceFixedClockSeconds(std::uint32_t seconds);
    void clearFixedClock();
    bool setChannelVoltsPerDivision(std::size_t channel, double voltsPerDivision);
    bool setTimebaseSecondsPerDivision(double secondsPerDivision);
    bool setChannelTimebaseSecondsPerDivision(std::size_t ch, double secondsPerDivision);
    bool setChannelTimebaseIndexDirect(std::size_t ch, int index);
    void setChannelLabel(std::size_t ch, std::string_view label);
    void setChannelLabelPos(std::size_t ch, std::uint16_t xMilli, std::uint16_t yMilli);
    void dropChannel(std::size_t ch, std::size_t targetDiagram, DropZone zone);
    void setChannelOffsetDivisions(std::size_t ch, double divisions);
    void setChannelOffsetVolts(std::size_t ch, double volts);
    void setCursorFraction(int which, double fraction);
    void setCursorYVolts(int which, double volts);
    void setZoomWindow(double centerFraction, double widthFraction);
    void knobTurn(int steps);
    void setTriggerLevelVolts(double volts);
    void setTriggerWindowLevels(double lowerVolts, double upperVolts);
    void setXyMode(bool enabled);
    void setRefSource(std::size_t source);
    void captureRefWaveform();
    void captureRefWaveform(std::size_t source);
    bool exportRefWaveform(RefWaveformExport& out) const;
    bool importRefWaveform(const RefWaveformExport& in);
    void toggleRefWaveform();
    void clearRefWaveform();
    void setLanguage(std::string_view language);
    void setHorizontalPositionDivisions(double divisions);
    void setTileText(int index, std::string_view value);
    ValueUnitKind tileUnitKind(int index) const;
    bool setTileNumericValue(int index, double siValue);
    void showInfoToast(std::string_view text);
    void tickToast(double deltaSeconds);
    void stepChannelScale(int steps);
    void stepTimebasePublic(int steps);
    void setDisplayIntensity(bool grid, int percentage);
    void setPersistenceMode(PersistenceMode mode);
    void setTraceStyle(TraceStyle style);
    void clearPersistence();
    std::uint32_t persistenceGeneration() const { return persistenceGeneration_; }
    std::uint32_t refGeneration() const { return refGeneration_; }
    void setExternalRollSampleOffset(std::size_t sampleOffset);
    void markNotificationsRead();
    void clearNotifications();
    void setAcquisitionMode(AcquisitionMode mode, std::size_t averageCount = 2);
    void setMemoryDepth(MemoryDepth depth);
    void setSpectrumWindow(SpectrumWindow window);
    void setSpectrumFftSize(SpectrumFftSize size);
    void setSpectrumAvgMode(SpectrumAvgMode mode);
    void resetSpectrumAverage();
    void configureTrigger(TriggerType type, TriggerSlope slope, PulseCondition condition,
                         double pulseWidthSeconds, bool noiseReject);
    void setTriggerSource(std::size_t channel);
    bool addMeasurementItem(std::size_t source, MeasurementType type);
    bool removeMeasurementItem(std::size_t index);
    void clearMeasurementItems();
    void setCursorTracking(bool enabled, std::size_t channel);
    void configureMath(bool enabled, MathOperation operation, std::size_t sourceA, std::size_t sourceB);
    void setZoomTimebaseIndex(int index);
    enum class StorageSavePolicy : std::uint8_t { AutoPreferSd = 0, InternalOnly = 1, SdOnly = 2 };
    enum class StorageUiAction : std::uint8_t {
        SavePng = 0, SavePdf = 1, RefreshList = 2, DeleteSelected = 3, CopySelected = 4, PolicyChanged = 5
    };
    struct StorageFileItem {
        FixedString<71> path{};
        std::uint32_t size = 0;
        bool isDir = false;
        bool pathTruncated = false;
    };
    using StorageActionHandler = void (*)(StorageUiAction action, const char* arg, void* ctx);
    static constexpr std::size_t kStorageFileListCapacity = 8U;

    StorageSavePolicy storageSavePolicy() const { return storageSavePolicy_; }
    void setStorageSavePolicy(StorageSavePolicy policy);
    bool storageSdOnline() const { return storageSdOnline_; }
    std::string_view storageStatus() const { return storageStatus_.view(); }
    std::size_t storageFileCount() const { return storageFileCount_; }
    std::size_t storageSelectedIndex() const { return storageSelectedIndex_; }
    const std::array<StorageFileItem, kStorageFileListCapacity>& storageFiles() const { return storageFiles_; }
    void setStorageActionHandler(StorageActionHandler handler, void* ctx);
    using PreAutoSetHook = void (*)(void* ctx);
    void setPreAutoSetHook(PreAutoSetHook hook, void* ctx)
    {
        preAutoSetHook_ = hook;
        preAutoSetCtx_ = ctx;
    }
    using ExternalHistorySelectHook = bool (*)(std::uint64_t frameIndex, void* ctx);
    void setExternalHistoryHook(ExternalHistorySelectHook hook, void* ctx)
    {
        externalHistoryHook_ = hook;
        externalHistoryCtx_ = ctx;
    }
    void setExternalHistoryRange(std::uint64_t oldestIndex, std::uint64_t latestIndex,
                                 std::uint64_t currentIndex);
    std::uint64_t externalHistoryOldest() const { return externalHistoryOldest_; }
    std::uint64_t externalHistoryLatest() const { return externalHistoryLatest_; }
    void stepHistoryPublic(int steps);
    void setStorageSnapshot(const StorageFileItem* items, std::size_t count,
                            bool sdOnline, std::string_view statusText);
    void requestStorageAction(StorageUiAction action, const char* arg = nullptr);

    using CsvSink = bool (*)(void* context, std::string_view chunk);
    bool exportCsv(double startSeconds, double stepSeconds, std::size_t samples,
                   CsvSink sink, void* context) const;
    std::size_t saveSettings(std::uint8_t* buffer, std::size_t capacity) const;
    bool loadSettings(const std::uint8_t* buffer, std::size_t size);
    bool ingestExternalCapture(const ExternalCaptureView& capture);
    void clearExternalCapture();
    MeasurementValues rawMeasurements(std::size_t ch) const;
    StateLevelsSummary stateLevels(std::size_t ch) const;

private:
    enum class AnalysisKind { Measurement, Cursors, Spectrum, DiagramSet, Math, ConfiguredMeasurement };
    enum class DiagramArrangement { Auto, Overlay, Manual };
    enum class TriggerState { Stop, Triggered, Ready, Auto };
    enum class EditGroup : std::uint8_t {
        None, ChannelOffset, HorizontalPos, TriggerLevel, CursorX, CursorY, ZoomWindow, DisplayIntensity
    };

    struct AnalysisObject {
        AnalysisKind kind;
        std::size_t index;
        bool operator==(const AnalysisObject& other) const;
    };

    struct Settings {
        Settings();
        bool operator==(const Settings& other) const;

        std::array<ChannelState, kChannelCount> channels;
        CaptureMode captureMode = CaptureMode::Auto;
        bool running = true;
        std::size_t triggerSource = 0;
        bool triggerRising = true;
        double triggerLevel = 0.0;
        double triggerDelay = 0.0;
        double triggerHoldoff = 0.0;
        int timebaseIndex = 3;
        std::array<std::int8_t, kChannelCount> channelTimebaseIndex{{3, 3, 3, 3}};
        double horizontalPosition = 0.0;
        int horizontalReference = 1;
        std::array<double, 2> cursorX{{0.35, 0.65}};
        std::array<double, 2> cursorY{{-0.05, 0.05}};
        int spectrumSpanIndex = 3;
        SpectrumWindow spectrumWindow = SpectrumWindow::Hann;
        std::array<bool, 4> measurementEnabled{{true, true, true, true}};
        ZoomState zoom;
        StaticVector<DiagramSetState, kDiagramSetCapacity> diagramSets;
        StaticVector<DiagramArrangement, kDiagramSetCapacity> diagramArrangements;
        std::size_t activeDiagramSet = 0;
        std::size_t nextDiagramSetNumber = 2;
        StaticVector<AnalysisObject, kAnalysisCapacity> analysis;
        Text24 language = "English";
        int brightness = 100;
        int presetSlot = 0;
        std::optional<std::uint64_t> historyFrame;
        AcquisitionMode acquisitionMode = AcquisitionMode::Sample;
        std::size_t averageCount = 2;
        TriggerType triggerType = TriggerType::Edge;
        TriggerSlope triggerSlope = TriggerSlope::Rising;
        PulseCondition pulseCondition = PulseCondition::Less;
        double pulseWidthSeconds = 0.5e-6;
        bool triggerNoiseReject = false;
        StaticVector<MeasurementResult, kMeasurementCapacity> measurementResults;
        std::size_t measurementSource = 0;
        MeasurementType measurementType = MeasurementType::Frequency;
        bool cursorTrackWaveform = false;
        std::size_t cursorTrackChannel = 0;
        bool mathEnabled = false;
        MathOperation mathOperation = MathOperation::Add;
        std::size_t mathSourceA = 0;
        std::size_t mathSourceB = 1;
        int zoomTimebaseIndex = 3;
        MemoryDepth memoryDepth = MemoryDepth::Auto;
        SpectrumFftSize spectrumFftSize = SpectrumFftSize::Pts1024;
        SpectrumAvgMode spectrumAvgMode = SpectrumAvgMode::Off;
        float triggerUpperLevel = 0.25f;
        float triggerLowerLevel = -0.25f;
        bool xyMode = false;
        bool refEnabled = false;
        std::uint8_t manualSampleRateIndex = 0; /* 0 = Auto, 1..11 = HMCAD1511 manual rate ladder */
        DisplaySettingsState display;
        BusConfig bus;
    };

    struct Trace {
        std::uint64_t index;
        double time;
        std::array<Coupling, kChannelCount> coupling;
        std::array<double, kChannelCount> skew;
    };

    enum class TileControl;
    void editTile(int index, int steps);
    DialogState buildDialog(StaticVector<TileControl, kDialogTileCapacity>* controls) const;
    void selectPage(MenuPage page);
    void useToolbar(ToolbarCommand command);
    void autoset();
    void setCaptureMode(CaptureMode mode);
    void toggleRunning();
    void resetAcquisition();
    void updateTriggerState();
    void capture(double time);
    const Trace& currentTrace() const;
    std::optional<double> triggerTime() const;
    MeasurementValues measurements(std::size_t ch) const;
    double measurementValue(std::size_t ch, MeasurementType type) const;
    double sampleAnalogVoltage(std::size_t ch, double t) const;
    void syncUnifiedTimebaseIfNeeded();
    void updateMeasurementStatistics();
    void changeHistory(int steps);
    void forceTrigger();
    void refreshTriggerState(const Settings& previous);
    void commit(Settings previous);
    void commitContinuous(EditGroup group, int target, Settings previous);
    void restore(StaticVector<Settings, kUndoCapacity>& from, StaticVector<Settings, kUndoCapacity>& to);
    void toggleChannel(std::size_t ch);
    void reflowDiagrams(std::size_t changedChannel);
    void addDiagramSet();
    void closeDiagramSet(std::size_t index);
    bool hasAnalysis(AnalysisKind kind) const;
    void toggleAnalysis(AnalysisKind kind);
    void addMeasurement();
    void deleteAnalysis();
    void stepScale(int steps);
    void stepTimebase(int steps);
    void stepSpectrumSpan(int steps);
    void addNotification(NotificationSeverity severity, std::string_view text, bool showToast = false);
    double cursorDeltaSeconds() const;
    static Text8 channelLabel(std::size_t ch);
    static std::string_view pageName(MenuPage page);
    static std::string_view modeName(CaptureMode mode);
    static std::string_view couplingLabel(Coupling coupling);
    static std::string_view bandwidthLabel(Bandwidth bandwidth);

    Settings settings_;
    StaticVector<Settings, kUndoCapacity> undo_;
    StaticVector<Settings, kRedoCapacity> redo_;
    std::array<std::optional<Settings>, kSettingsSlotCount> savedSetups_;
    StaticVector<NotificationItem, kNotificationCapacity> notifications_;
    std::size_t unreadNotificationCount_ = 0;
    ToastState toastState_;
    double elapsedSeconds_ = 0.0;
    std::size_t selectedChannel_ = 0;
    MenuPage page_ = MenuPage::Vertical;
    bool menuOpen_ = false;
    std::uint64_t revision_ = 1;
    std::uint64_t busDataRevision_ = 0;
    std::uint64_t waveformRevision_ = 1;
    std::uint64_t statusHeaderRevision_ = 1;
    bool fixedClockEnabled_ = false;
    int fixedYear_ = 2026;
    int fixedMonth_ = 1;
    int fixedDay_ = 1;
    std::uint32_t fixedSecondsOfDay_ = 0;
    std::uint32_t persistenceGeneration_ = 0;
    std::uint32_t spectrumAvgResetGen_ = 0;
    static constexpr std::size_t kRefSampleCount = 512;
    static constexpr std::size_t kRefLegacySampleCount = 256;
    std::array<std::int16_t, kRefSampleCount> refSamples_{}; // Physical volts normalized to refVoltageScale_ (+/-32767)
    double refStartTime_ = -5.0e-6;
    double refSpanSeconds_ = 10.0e-6;
    double refVoltageScale_ = 1.0;
    float refVoltsPerDiv_ = 0.2f;
    float refSecPerDiv_ = 1.0e-6f;
    std::uint8_t refChannel_ = 0;
    std::uint8_t refSource_ = 0;
    bool refPeakMode_ = false;
    bool refCapturedInverted_ = false;
    bool refValid_ = false;
    std::uint32_t refGeneration_ = 0;
    std::uint32_t autoSetGeneration_ = 0;
    std::array<std::uint16_t, kChannelCount> channelLabelPosX_{{180U, 180U, 180U, 180U}};
    std::array<std::uint16_t, kChannelCount> channelLabelPosY_{{120U, 240U, 360U, 480U}};
    EditGroup lastEditGroup_ = EditGroup::None;
    int lastEditTarget_ = -1;
    ExternalCaptureView externalCapture_{};
    std::array<double, kChannelCount> externalCaptureMeanVolts_{};
    bool externalCaptureActive_ = false;
    int section_ = 0;
    int activeTile_ = 0;
    TriggerState triggerState_ = TriggerState::Auto;
    double autoTime_ = 0.0;
    double triggerElapsed_ = 0.0;
    StaticVector<Trace, kHistoryCapacity> traces_;
    std::uint64_t nextTraceIndex_ = 1;
    void resetBus();
    void refreshBusEvents();
    dsp::ProtocolDecodeResult decodeBus(const ExternalCaptureView& capture, std::size_t first,
                                        std::size_t count, dsp::ProtocolEventSink sink,
                                        dsp::I2cDecodeState* i2c = nullptr,
                                        dsp::SpiDecodeState* spi = nullptr) const;
    std::array<freescope::dsp::ProtocolEvent, kBusEventCapacity> busEvents_{};
    std::size_t busEventCount_ = 0;
    std::size_t busEventPage_ = 0;
    dsp::ProtocolSearchCursor busSearch_;
    dsp::I2cDecodeState busI2cSearch_;
    dsp::SpiDecodeState busSpiSearch_;
    std::optional<dsp::ProtocolEvent> busSearchMatch_;
    std::uint64_t busCaptureRevision_ = 0;
    double busWindowStart_ = 0.0;
    double busWindowEnd_ = 0.0;
    double busPanSeconds_ = 0.0;
    std::size_t busCaptureSize_ = 0;
    bool busSearchExhausted_ = false;

    StorageSavePolicy storageSavePolicy_ = StorageSavePolicy::AutoPreferSd;
    std::array<StorageFileItem, kStorageFileListCapacity> storageFiles_{};
    std::size_t storageFileCount_ = 0;
    std::size_t storageSelectedIndex_ = 0;
    bool storageSdOnline_ = false;
    FixedString<63> storageStatus_{"Ready"};
    StorageActionHandler storageHandler_ = nullptr;
    void* storageHandlerCtx_ = nullptr;
    PreAutoSetHook preAutoSetHook_ = nullptr;
    void* preAutoSetCtx_ = nullptr;
    ExternalHistorySelectHook externalHistoryHook_ = nullptr;
    void* externalHistoryCtx_ = nullptr;
    std::uint64_t externalHistoryOldest_ = 0;
    std::uint64_t externalHistoryLatest_ = 0;
    std::uint64_t externalHistoryCurrent_ = 0;

    mutable std::uint64_t cachedRevision_ = 0;
    mutable std::uint64_t cachedWaveformRevision_ = 0;
    mutable StatusHeaderState statusHeaderCache_;
    mutable StaticVector<SignalCardState, kTraceCount> signalCardsCache_;
    mutable StaticVector<ActivatorState, kActivatorCapacity> activatorsCache_;
    mutable DialogState dialogCache_;
    mutable StaticVector<NavItemState, kNavItemCapacity> navItemsCache_;
    mutable ResultTableState resultTableCache_;
    mutable std::array<SaveRecallSlotState, kVisibleSettingsSlotCount> saveRecallSlotsCache_{};

    void refreshCachedState() const;
    void buildCachedStatusHeader() const;
    void buildCachedResultTable() const;
    void buildCachedSaveRecallSlots() const;
    void markRevisionChanged();
    std::size_t encodeSettingsSnapshot(const Settings& settings, std::uint8_t* buffer,
                                       std::size_t capacity) const;
    bool decodeSettingsSnapshot(Settings& settings, const std::uint8_t* buffer,
                                std::size_t size) const;
    bool loadSettingsData(const std::uint8_t* buffer, std::size_t size);
};

} // namespace freescope
