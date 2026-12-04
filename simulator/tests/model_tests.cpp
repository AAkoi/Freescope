#include "core_fft.hpp"
#include "scope_format.hpp"
#include "scope_model.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <limits>
#include <vector>
#include <new>
#include <string_view>

std::size_t gAllocationCount = 0;
bool gCountAllocations = false;

void* operator new(std::size_t size)
{
    if(gCountAllocations) {
        ++gAllocationCount;
    }
    if(void* memory = std::malloc(size)) {
        return memory;
    }
    std::abort();
}

void* operator new[](std::size_t size)
{
    if(gCountAllocations) {
        ++gAllocationCount;
    }
    if(void* memory = std::malloc(size)) {
        return memory;
    }
    std::abort();
}

void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete[](void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
void operator delete[](void* memory, std::size_t) noexcept { std::free(memory); }

using namespace freescope;

namespace {

bool near(double a, double b)
{
    return std::abs(a - b) < 1e-12;
}

void toolbar(ScopeModel& model, ToolbarCommand command)
{
    model.dispatch(UiAction::Toolbar, static_cast<int>(command));
}

void open(ScopeModel& model, MenuPage page)
{
    model.dispatch(UiAction::SelectPage, static_cast<int>(page));
    assert(model.menuOpen());
    assert(model.page() == page);
}

int tileIndex(const ScopeModel& model, std::string_view title)
{
    const auto dialog = model.dialog();
    const auto found = std::find_if(dialog.tiles.begin(), dialog.tiles.end(), [title](const DialogTile& tile) {
        return tile.title == title;
    });
    assert(found != dialog.tiles.end());
    return static_cast<int>(found - dialog.tiles.begin());
}

DialogTile tile(const ScopeModel& model, std::string_view title)
{
    return model.dialog().tiles[tileIndex(model, title)];
}

void edit(ScopeModel& model, std::string_view title, int steps = 0)
{
    model.dispatch(UiAction::TileActivate, tileIndex(model, title), steps);
}

void assertMasks(const ScopeModel& model, std::initializer_list<std::uint32_t> expected)
{
    const auto& masks = model.diagramSets()[model.activeDiagramSet()].masks;
    assert(masks.size() == expected.size());
    std::size_t index = 0;
    for(const auto mask : expected) {
        assert(masks[index++] == mask);
    }
}

void testTrigger()
{
    ScopeModel model;
    const auto state = [&model] { return model.statusHeader().triggerState; };
    assert(state() == "Trig'd");
    model.setTriggerLevelVolts(0.2);
    model.advance(0.016);
    assert(state() == "Trig'd");
    assert(std::abs(model.sampleVoltage(0, 0) - 0.2) < 0.01);
    model.setHorizontalPositionDivisions(1);
    toolbar(model, ToolbarCommand::Undo);
    assert(state() == "Trig'd");
    assert(model.sampleVoltage(0, -1e-9) < model.sampleVoltage(0, 1e-9));
    const double crossingTime = std::asin(0.5) / (2.0 * std::acos(-1.0) * 1e6);
    const double shared = 0.6 * std::sin(2.0 * std::acos(-1.0) * 0.75e6 * crossingTime + 0.7);
    assert(std::abs(model.sampleVoltage(1, 0) - shared) < 0.02);
    model.advance(0.030);
    assert(std::abs(model.sampleVoltage(1, 0) - shared) < 0.02);

    open(model, MenuPage::Trigger);
    edit(model, "Slope");
    model.advance(0.016);
    assert(model.sampleVoltage(0, -1e-9) > model.sampleVoltage(0, 1e-9));
    model.setTriggerLevelVolts(0.4);
    model.advance(0.016);
    assert(state() == "Auto");
    const double freeRunning = model.sampleVoltage(0, 0);
    model.advance(0.016);
    assert(!near(model.sampleVoltage(0, 0), freeRunning));

    edit(model, "Mode", 1);
    assert(model.captureMode() == CaptureMode::Normal);
    assert(state() == "Ready");
    const double frozen = model.sampleVoltage(0, 0);
    const auto untriggered = model.historyIndex();
    model.advance(0.016);
    assert(model.historyIndex() == untriggered);
    assert(model.sampleVoltage(0, 0) == frozen);
    model.setTriggerLevelVolts(0.1);
    model.advance(0.016);
    assert(state() == "Trig'd");
    assert(std::abs(model.sampleVoltage(0, 0) - 0.1) < 0.01);
    model.dispatch(UiAction::RunStop);
    assert(state() == "Stop");
    model.advance(0.016);
    assert(std::abs(model.sampleVoltage(0, 0) - 0.1) < 0.01);
    model.dispatch(UiAction::RunStop);
    assert(model.captureMode() == CaptureMode::Normal && state() == "Ready");

    model.setTriggerLevelVolts(2);
    model.dispatch(UiAction::Single);
    model.advance(0.016);
    assert(model.isRunning() && state() == "Ready");
    const auto armed = model.historyIndex();
    model.setTriggerLevelVolts(-0.1);
    model.advance(0.016);
    assert(!model.isRunning() && state() == "Stop");
    assert(model.historyIndex() == armed + 1);
    assert(std::abs(model.sampleVoltage(0, 0) + 0.1) < 0.01);
    model.advance(0.016);
    assert(model.historyIndex() == armed + 1);
    model.dispatch(UiAction::Force);
    assert(model.historyIndex() == armed + 2 && state() == "Stop");
    model.advance(0.016);
    assert(model.historyIndex() == armed + 2);
    edit(model, "Mode", -1);
    model.setTriggerLevelVolts(2);
    model.dispatch(UiAction::Force);
    assert(state() == "Trig'd");
    model.advance(0.016);
    assert(state() == "Ready" && model.historyIndex() == armed + 3);
    model.dispatch(UiAction::Single);
    model.dispatch(UiAction::Force);
    assert(state() == "Stop" && model.historyIndex() == armed + 4);
}

void testAcquisitionHistory()
{
    ScopeModel model;
    model.setTriggerLevelVolts(0.2);
    model.advance(0.016);
    model.setTriggerLevelVolts(0.1);
    model.advance(0.016);
    open(model, MenuPage::Acquisition);
    edit(model, "History frame", -1);
    assert(model.historyIndex() == 2 && !model.isRunning());
    assert(std::abs(model.sampleVoltage(0, 0) - 0.2) < 0.01);
    edit(model, "History frame", -1);
    assert(model.historyIndex() == 1 && near(model.sampleVoltage(0, 0), 0.0));
    toolbar(model, ToolbarCommand::Undo);
    assert(model.historyIndex() == 2);
    toolbar(model, ToolbarCommand::Undo);
    assert(model.isRunning() && model.historyIndex() == 3);
    toolbar(model, ToolbarCommand::Redo);
    assert(!model.isRunning() && model.historyIndex() == 2);
}

void testVertical()
{
    ScopeModel model;
    open(model, MenuPage::Vertical);
    const auto dialog = model.dialog();
    assert(dialog.title == "Vertical");
    assert(dialog.sections.size() == 5);
    assert(dialog.sections[0] == "Setup" && dialog.sections[1] == "Bandwidth" &&
           dialog.sections[2] == "Probe" && dialog.sections[3] == "Probe Info" && dialog.sections[4] == "Other");
    assert(dialog.channelTabs.size() == 4);
    assert(dialog.channelTabs[0] == "C1" && dialog.channelTabs[1] == "C2" &&
           dialog.channelTabs[2] == "C3" && dialog.channelTabs[3] == "C4");
    assert(dialog.channelTabEnabled.size() == 4);
    assert(dialog.channelTabEnabled[0] && dialog.channelTabEnabled[1] && dialog.channelTabEnabled[2] &&
           !dialog.channelTabEnabled[3]);
    assert(dialog.activeChannelTab == 0);
    assert(dialog.tiles.size() == 10);
    const std::array<std::pair<int, int>, 10> expectedPositions{{
        {0, 0}, {0, 1}, {1, 1}, {0, 2}, {1, 2}, {0, 3}, {1, 3}, {0, 4}, {0, 5}, {0, 6},
    }};
    for(std::size_t i = 0; i < dialog.tiles.size(); ++i) {
        assert(dialog.tiles[i].enabled);
        assert(dialog.tiles[i].column == expectedPositions[i].first);
        assert(dialog.tiles[i].row == expectedPositions[i].second);
    }
    assert(tile(model, "Show channel").on);
    assert(tile(model, "Vertical scale").value == "100 mV/div");
    assert(tile(model, "Offset").value == "0 V");
    assert(tile(model, "Position").value == "0 div");
    assert(tile(model, "Bandwidth").value == "Full");
    assert(tile(model, "Coupling").value == "DC");
    assert(tile(model, "Termination").value == u8"50 \u03A9");
    assert(!tile(model, "Invert channel").on);
    assert(tile(model, "Label").kind == TileKind::Text && tile(model, "Label").value.empty());
    assert(tile(model, "Skew").value == "0 s");
    assert(model.signalCards()[0].scale == "100 mV/");
    assert(model.signalCards()[0].coupling == u8"DC 50 \u03A9");

    edit(model, "Vertical scale");
    const std::array<std::string_view, 5> steps{"200 mV/div", "500 mV/div", "1 V/div", "2 V/div", "5 V/div"};
    for(const auto scale : steps) {
        model.knobTurn(1);
        assert(tile(model, "Vertical scale").value == scale);
    }
    model.knobTurn(std::numeric_limits<int>::max());
    assert(tile(model, "Vertical scale").value == "5 V/div");
    model.knobTurn(std::numeric_limits<int>::min());
    assert(tile(model, "Vertical scale").value == "10 mV/div");
    model.dispatch(UiAction::CloseMenu);
    model.knobTurn(3);
    assert(near(model.selectedChannel().voltsPerDivision, 0.1));
    open(model, MenuPage::Vertical);

    edit(model, "Offset", 2);
    edit(model, "Position", 1);
    edit(model, "Invert channel");
    assert(near(model.displayDivisions(0, 0.18), -1.75));
    assert(model.verticalTickLabel(0, -1) == "105 mV");
    model.setTileText(tileIndex(model, "Label"), "Input");
    assert(tile(model, "Label").value == "Input");
    edit(model, "Skew", 1);
    assert(tile(model, "Skew").value == "20 ns");
    edit(model, "Coupling");
    assert(tile(model, "Coupling").value == "AC" && model.selectedChannel().acCoupled);
    edit(model, "Coupling");
    assert(tile(model, "Coupling").value == "GND");
    model.advance(0.016);
    assert(model.sampleVoltage(0, 0.1e-6) == 0);
    edit(model, "Coupling");
    assert(tile(model, "Coupling").value == "DC");

    model.dispatch(UiAction::SelectSection, 1);
    assert(model.dialog().tiles.size() == 2);
    edit(model, "Bandwidth");
    assert(tile(model, "Bandwidth").value == "20 MHz" && model.signalCards()[0].bandwidth == "20 MHz");
    edit(model, "Limit bandwidth");
    assert(model.signalCards()[0].bandwidth == "Full");
    edit(model, "Bandwidth");
    assert(model.signalCards()[0].bandwidth == "20 MHz");
    edit(model, "Bandwidth");
    assert(model.signalCards()[0].bandwidth == "200 MHz");
    model.dispatch(UiAction::SelectSection, 2);
    edit(model, "Attenuation", -1);
    assert(tile(model, "Attenuation").value == "1000X");
    model.dispatch(UiAction::SelectSection, 3);
    const auto info = model.dialog();
    assert(!info.tiles.empty());
    for(const auto& item : info.tiles) {
        assert(item.kind == TileKind::Text && !item.enabled);
    }
    model.dispatch(UiAction::SelectSection, 4);
    edit(model, "Zero offset");
    assert(model.selectedChannel().offsetVolts == 0.0);
    model.dispatch(UiAction::SelectChannel, 3);
    assert(model.dialog().activeChannelTab == 3 && !model.channels()[3].enabled);
}

void testDiagrams()
{
    ScopeModel model;
    assertMasks(model, {2, 4, 1});
    const auto overlay = DropZone::Overlay;
    model.dropChannel(3, 0, overlay);
    model.dropChannel(0, 5, overlay);
    assertMasks(model, {2, 4, 1});
    model.dispatch(UiAction::ToggleChannel, 3);
    assertMasks(model, {1, 2, 4, 8});
    model.dropChannel(3, 0, DropZone::Above);
    assertMasks(model, {1, 2, 4, 8});
    model.dropChannel(3, 0, overlay);
    assertMasks(model, {9, 2, 4});
    model.dispatch(UiAction::ToggleChannel, 1);
    assertMasks(model, {9, 4});
    model.dispatch(UiAction::ToggleChannel, 1);
    assertMasks(model, {9, 4, 2});
    model.dropChannel(3, 1, DropZone::Left);
    assertMasks(model, {1, 8, 4, 2});
    toolbar(model, ToolbarCommand::Undo);
    assertMasks(model, {9, 4, 2});
    toolbar(model, ToolbarCommand::Redo);
    assertMasks(model, {1, 8, 4, 2});

    for(const auto zone : {DropZone::Left, DropZone::Right, DropZone::Above, DropZone::Below}) {
        model.dispatch(UiAction::AddDiagramSet);
        assert(model.activeDiagramSet() == 1);
        assertMasks(model, {15});
        model.dropChannel(2, 0, zone);
        if(zone == DropZone::Left || zone == DropZone::Above) {
            assertMasks(model, {4, 11});
        }
        else {
            assertMasks(model, {11, 4});
        }
        model.dispatch(UiAction::CloseDiagramSet, 1);
        assert(model.diagramSets().size() == 1);
    }
    for(int ch = 0; ch < 4; ++ch) {
        model.dispatch(UiAction::ToggleChannel, ch);
    }
    assertMasks(model, {});
    model.dispatch(UiAction::ToggleChannel, 1);
    assertMasks(model, {2});
}

void testAnalysisAndPreset()
{
    ScopeModel model;
    assert(!model.toolbarState(ToolbarCommand::Undo).enabled);
    assert(!model.toolbarState(ToolbarCommand::Annotate).enabled);
    model.setHorizontalPositionDivisions(1.0);
    toolbar(model, ToolbarCommand::Undo);
    assert(model.horizontalPositionDivisions() == 0.0);
    assert(model.toolbarState(ToolbarCommand::Redo).enabled);
    model.setHorizontalPositionDivisions(0.0);
    assert(model.toolbarState(ToolbarCommand::Redo).enabled);
    toolbar(model, ToolbarCommand::Redo);
    assert(model.horizontalPositionDivisions() == 1.0);
    toolbar(model, ToolbarCommand::Undo);
    model.setTriggerLevelVolts(0.1);
    assert(!model.toolbarState(ToolbarCommand::Redo).enabled);

    model.dispatch(UiAction::AddDiagramSet);
    assert(model.diagramSets().back().name == "Diagram Set 2");
    toolbar(model, ToolbarCommand::AddSpectrum);
    assert(model.activators().back().active);
    toolbar(model, ToolbarCommand::AddCursor);
    assert(model.page() == MenuPage::Cursor && model.cursorsEnabled());
    toolbar(model, ToolbarCommand::Measure);
    assert(model.page() == MenuPage::Measurement && model.toolbarState(ToolbarCommand::Measure).active);
    const auto table = model.resultTable();
    assert(table.visible && table.cells.size() == 11);
    assert(table.cells[0].first == "C1 f" && table.cells[0].second == "1.000 MHz");
    assert(table.cells[1].first == "C1 Vpp" && table.cells[1].second == "800 mV");
    assert(table.cells[6].first == u8"\u0394x" && table.cells[6].second == "600 ns");
    edit(model, "Type");
    assert(tile(model, "Type").value == "Period");
    assert(model.resultTable().cells.front().first == "C1 f");
    toolbar(model, ToolbarCommand::Delete);
    assert(!model.toolbarState(ToolbarCommand::Measure).active && model.resultTable().visible);
    toolbar(model, ToolbarCommand::Delete);
    assert(!model.cursorsEnabled() && !model.resultTable().visible);
    toolbar(model, ToolbarCommand::Delete);
    assert(!model.spectrumEnabled() && model.diagramSets().size() == 2);
    toolbar(model, ToolbarCommand::Delete);
    assert(model.diagramSets().size() == 1 && !model.toolbarState(ToolbarCommand::Delete).enabled);
    toolbar(model, ToolbarCommand::Undo);
    assert(model.diagramSets().size() == 2 && model.activeDiagramSet() == 1);
    toolbar(model, ToolbarCommand::Zoom);
    model.setZoomWindow(0.1, 0.6);
    assert(near(model.zoomState().centerFraction, 0.3));
    assert(model.toolbarState(ToolbarCommand::Zoom).active);
    model.dispatch(UiAction::ToggleChannel, 3);
    toolbar(model, ToolbarCommand::Preset);
    assert(!model.channels()[3].enabled && model.selectedChannelIndex() == 0);
    assertMasks(model, {2, 4, 1});
    assert(!model.zoomState().active && model.zoomState().widthFraction == 0.2);
    assert(model.triggerLevelVolts() == 0.0 && model.isRunning() && model.historyIndex() == 1);
    assert(model.diagramSets().size() == 1 && !model.menuOpen() && model.page() == MenuPage::Vertical);
    toolbar(model, ToolbarCommand::Undo);
    assert(model.diagramSets().size() == 2 && model.zoomState().active && model.channels()[3].enabled);
}

void testAxisAndOtherPages()
{
    ScopeModel model;
    open(model, MenuPage::Horizontal);
    edit(model, "Timebase", -3);
    model.setHorizontalPositionDivisions(1.0);
    edit(model, "Delay", 10);
    assert(model.horizontalTickLabel(1) == "-40 ns");
    assert(model.horizontalTickLabel(3) == "0 s");
    for(int tick = 0; tick <= 10; ++tick) {
        const double time = (tick - 5 + model.horizontalPositionDivisions()) * model.secondsPerDivision() +
                            model.triggerDelaySeconds();
        assert(near(model.screenTime(tick / 10.0), time));
        assert(model.horizontalTickLabel(tick) == format::time(model.screenTime(tick / 10.0)));
    }
    const auto header = model.statusHeader();
    assert(header.timePerDiv == "20 ns/" && header.horizontalPos == "40 ns");
    /* 3 active analog channels on HMCAD1511: capped at 250 MSa/s (never 12.5 GSa/s!). */
    assert(header.sampleRate == "250 MSa/s" && header.recordLength == "50 pts");
    assert(header.date.size() == 10 && header.time.size() == 8);
    const auto nav = model.navItems();
    assert(nav.size() == 11 && nav[7].enabled && nav[1].selected && nav[8].label == "Bus");

    toolbar(model, ToolbarCommand::Settings);
    assert(model.dialog().tiles.size() == 6);
    model.setDisplayIntensity(false, 90);
    model.setDisplayIntensity(false, 80);
    assert(tile(model, "Waveform intensity").value == "80%");
    toolbar(model, ToolbarCommand::Undo);
    assert(tile(model, "Waveform intensity").value == "100%");
    open(model, MenuPage::Spectrum);
    edit(model, "Span", 1);
    edit(model, "Window");
    assert(model.spectrumSpanHz() == 2e6 && model.spectrumWindow() == SpectrumWindow::Hamming);
    open(model, MenuPage::Cursor);
    model.setCursorFraction(1, 0.75);
    edit(model, "Y2", 2);
    assert(near(model.cursorYVolts(1), 0.07));
    assert(tile(model, "X2").value == "90 ns");

    open(model, MenuPage::SaveRecall);
    assert(!tile(model, "Slot 1").on);
    edit(model, "Slot 1", -1);
    model.setHorizontalPositionDivisions(0.0);
    edit(model, "Slot 1", 1);
    assert(model.horizontalPositionDivisions() == 1.0);
    toolbar(model, ToolbarCommand::Undo);
    assert(model.horizontalPositionDivisions() == 0.0);
    edit(model, "Slot 1", 1);
    assert(model.unreadNotificationCount() > 0);
}

void testRevisionSemantics()
{
    ScopeModel model;
    const auto initialRevision = model.revision();
    const auto initialWaveformRevision = model.waveformRevision();
    (void)model.statusHeader();
    (void)model.statusHeader();
    assert(model.revision() == initialRevision);
    assert(model.waveformRevision() == initialWaveformRevision);

    model.advance(0.0);
    assert(model.revision() == initialRevision && model.waveformRevision() == initialWaveformRevision);
    model.setHorizontalPositionDivisions(1.0);
    assert(model.revision() == initialRevision + 1);
    model.setHorizontalPositionDivisions(1.0);
    assert(model.revision() == initialRevision + 1);

    model.setTriggerLevelVolts(2.0);
    const auto beforeFreeRun = model.revision();
    const auto beforeFreeRunWave = model.waveformRevision();
    model.advance(0.01);
    assert(model.revision() == beforeFreeRun + 1);
    assert(model.waveformRevision() == beforeFreeRunWave + 1);
    assert(model.statusHeader().triggerState == "Auto");

    const auto beforeStop = model.revision();
    model.dispatch(UiAction::RunStop);
    assert(model.revision() == beforeStop + 1);
    const auto stoppedRevision = model.revision();
    const auto stoppedWave = model.waveformRevision();
    model.advance(0.1);
    assert(model.revision() == stoppedRevision && model.waveformRevision() == stoppedWave);
}

struct CsvBuffer {
    char bytes[1024]{};
    std::size_t size = 0;
};

bool appendCsv(void* context, std::string_view chunk)
{
    auto& buffer = *static_cast<CsvBuffer*>(context);
    if(chunk.size() > sizeof(buffer.bytes) - buffer.size) {
        return false;
    }
    std::memcpy(buffer.bytes + buffer.size, chunk.data(), chunk.size());
    buffer.size += chunk.size();
    return true;
}

void testAcquisitionAndMeasurementFeatures()
{
    ScopeModel model;
    const double sampleValue = model.sampleVoltage(0, 0.173e-6);
    model.setAcquisitionMode(AcquisitionMode::Average, 8);
    assert(model.acquisitionMode() == AcquisitionMode::Average && model.averageCount() == 8);
    const double averagedValue = model.sampleVoltage(0, 0.173e-6);
    assert(std::abs(sampleValue - averagedValue) > 1e-7);
    model.setAcquisitionMode(AcquisitionMode::Average, 1000);
    assert(model.averageCount() == 64);
    model.setAcquisitionMode(AcquisitionMode::HighRes);
    assert(model.statusHeader().acquisitionMode == "High Res");
    model.setAcquisitionMode(AcquisitionMode::PeakDetect);
    assert(model.acquisitionMode() == AcquisitionMode::PeakDetect);
    open(model, MenuPage::Acquisition);
    assert(tile(model, "Acquisition mode").value == "Peak Detect");

    ScopeModel peakDetect;
    peakDetect.dispatch(UiAction::SelectChannel, 2);
    std::array<double, 10000> sampledPulse{};
    for(std::size_t i = 0; i < sampledPulse.size(); ++i) {
        sampledPulse[i] = peakDetect.sampleVoltage(2, static_cast<double>(i) * 0.2e-9);
    }
    peakDetect.setAcquisitionMode(AcquisitionMode::PeakDetect);
    bool recoveredNarrowPeak = false;
    for(std::size_t i = 0; i < sampledPulse.size(); ++i) {
        const double detected = peakDetect.sampleVoltage(2, static_cast<double>(i) * 0.2e-9);
        recoveredNarrowPeak = recoveredNarrowPeak || std::abs(detected - sampledPulse[i]) > 0.1;
    }
    assert(recoveredNarrowPeak);

    constexpr std::array<MeasurementType, 8> types{
        MeasurementType::Frequency, MeasurementType::Period, MeasurementType::PeakToPeak,
        MeasurementType::Maximum, MeasurementType::Minimum, MeasurementType::Amplitude,
        MeasurementType::Rms, MeasurementType::Mean,
    };
    for(std::size_t i = 0; i < types.size(); ++i) {
        assert(model.addMeasurementItem(i % kChannelCount, types[i]));
    }
    assert(!model.addMeasurementItem(0, MeasurementType::RiseTime));
    assert(model.measurementResults().size() == 8);
    assert(model.measurementResults()[0].valid && model.measurementResults()[0].count == 1 &&
           model.resultTable().visible);
    const auto previousCount = model.historyIndex();
    model.dispatch(UiAction::Force);
    assert(model.historyIndex() == previousCount + 1);
    const auto& result = model.measurementResults()[0];
    assert(result.valid && result.count == 2 && result.minimum == result.current &&
           result.maximum == result.current && result.standardDeviation == 0.0);
    model.dispatch(UiAction::Force);
    assert(model.measurementResults()[0].count == 3);
    assert(model.measurementResults()[0].standardDeviation == 0.0);
    assert(model.resultTable().cells.size() >= 8U * 6U);
    toolbar(model, ToolbarCommand::Delete);
    assert(model.measurementResults().size() == 7);

    model.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Trigger));
    edit(model, "Source", 2);
    assert(model.triggerSource() == 2);
    model.configureTrigger(TriggerType::PulseWidth, TriggerSlope::Both, PulseCondition::Equal,
                           0.44e-6, true);
    assert(model.triggerType() == TriggerType::PulseWidth && model.triggerNoiseReject());
    assert(model.statusHeader().triggerSlope == "Both");
    model.advance(0.016);
    assert(model.statusHeader().triggerState == "Trig'd");
    edit(model, "Noise reject");
    assert(!model.triggerNoiseReject());
    model.configureTrigger(TriggerType::PulseWidth, TriggerSlope::Falling, PulseCondition::Greater,
                           2.0e-6, true);
    model.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Trigger));
    edit(model, "Mode", 1);
    assert(model.captureMode() == CaptureMode::Normal);
    const auto normalHistory = model.historyIndex();
    model.advance(0.016);
    assert(model.statusHeader().triggerState == "Ready" && model.historyIndex() == normalHistory);
    model.dispatch(UiAction::Force);
    assert(model.statusHeader().triggerState == "Trig'd" && model.historyIndex() == normalHistory + 1);
    model.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Trigger));
    edit(model, "Mode", 1);
    assert(model.captureMode() == CaptureMode::Single);
    const auto singleHistory = model.historyIndex();
    model.advance(0.016);
    assert(model.isRunning() && model.statusHeader().triggerState == "Ready");
    model.dispatch(UiAction::Force);
    assert(!model.isRunning() && model.statusHeader().triggerState == "Stop");
    assert(model.historyIndex() == singleHistory + 1);

    ScopeModel holdoff;
    open(holdoff, MenuPage::Trigger);
    edit(holdoff, "Source", 2);
    edit(holdoff, "Holdoff", 50);
    assert(holdoff.triggerSource() == 2 && holdoff.triggerNoiseReject() == false);
    holdoff.dispatch(UiAction::Force);
    const auto afterForce = holdoff.historyIndex();
    holdoff.advance(0.5e-6);
    assert(holdoff.historyIndex() == afterForce);
    holdoff.advance(0.6e-6);
    assert(holdoff.historyIndex() == afterForce + 1);

    ScopeModel allTypes;
    for(std::size_t index = 0; index < 8; ++index) {
        assert(allTypes.addMeasurementItem(0, static_cast<MeasurementType>(index + 4)));
    }
    allTypes.dispatch(UiAction::Force);
    for(const auto& item : allTypes.measurementResults()) {
        assert(item.valid && item.count == 2 && std::isfinite(item.current));
    }
    ScopeModel invalidMeasurement;
    open(invalidMeasurement, MenuPage::Vertical);
    edit(invalidMeasurement, "Coupling");
    edit(invalidMeasurement, "Coupling");
    assert(invalidMeasurement.selectedChannel().coupling == Coupling::GND);
    assert(invalidMeasurement.addMeasurementItem(0, MeasurementType::Rms));
    invalidMeasurement.dispatch(UiAction::Force);
    assert(!invalidMeasurement.measurementResults().back().valid);
    bool foundInvalid = false;
    for(const auto& cell : invalidMeasurement.resultTable().cells) {
        foundInvalid = foundInvalid || cell.second == "Invalid";
    }
    assert(foundInvalid);
}

void testCursorAutosetMathAndZoom()
{
    ScopeModel model;
    model.setCursorFraction(0, 0.3);
    model.setCursorFraction(1, 0.7);
    model.setCursorTracking(true, 0);
    assert(model.cursorTracksWaveform() && model.cursorTrackChannel() == 0);
    assert(near(model.cursorYVolts(0), model.sampleVoltage(0, model.screenTime(0.3))));
    model.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::AddCursor));
    const auto& cursorTable = model.resultTable();
    assert(cursorTable.visible && cursorTable.cells.size() == 7);
    assert(cursorTable.cells[2].first == u8"\u0394x" && cursorTable.cells[3].first == "1/Δx");

    model.dispatch(UiAction::SelectChannel, 1);
    const double beforeAutosetTimebase = model.secondsPerDivision();
    model.dispatch(UiAction::AutoSetup);
    assert(model.triggerSource() == 1 && model.captureMode() == CaptureMode::Auto);
    assert(near(model.selectedChannel().voltsPerDivision, 0.2));
    assert(near(model.secondsPerDivision(), 200e-9));
    assert(near(model.triggerLevelVolts(), 0.0));
    toolbar(model, ToolbarCommand::Undo);
    assert(near(model.secondsPerDivision(), beforeAutosetTimebase));
    assert(model.selectedChannelIndex() == 1);

    model.configureMath(true, MathOperation::Add, 0, 1);
    assert(model.mathEnabled() && model.signalCards().size() == kTraceCount);
    assert(model.signalCards().back().name == "M1" && model.activators()[0].active);
    assert((model.diagramSets()[0].masks.back() & (std::uint32_t{1} << kChannelCount)) != 0U);
    const double time = 0.123e-6;
    assert(near(model.sampleVoltage(kChannelCount, time), model.sampleVoltage(0, time) + model.sampleVoltage(1, time)));
    assert(near(model.displayDivisions(kChannelCount, model.sampleVoltage(kChannelCount, time)),
                model.sampleVoltage(kChannelCount, time) /
                    std::max(model.channels()[0].voltsPerDivision, model.channels()[1].voltsPerDivision)));
    model.configureMath(true, MathOperation::Subtract, 0, 1);
    assert(near(model.sampleVoltage(kChannelCount, time), model.sampleVoltage(0, time) - model.sampleVoltage(1, time)));
    model.configureMath(true, MathOperation::Multiply, 0, 1);
    assert(near(model.sampleVoltage(kChannelCount, time), model.sampleVoltage(0, time) * model.sampleVoltage(1, time)));
    model.configureMath(true, MathOperation::Invert, 0, 1);
    assert(near(model.sampleVoltage(kChannelCount, time), -model.sampleVoltage(0, time)));
    model.configureMath(true, MathOperation::Add, 0, 1);
    open(model, MenuPage::Measurement);
    edit(model, "Source", 4);
    assert(tile(model, "Source").value == "M1");
    edit(model, "Add measurement");
    assert(model.measurementResults().back().source == kChannelCount);
    model.dispatch(UiAction::Force);
    assert(model.measurementResults().back().valid);
    open(model, MenuPage::Cursor);
    model.setCursorTracking(true, kChannelCount);
    assert(model.cursorTrackChannel() == kChannelCount);
    assert(near(model.cursorYVolts(0), model.sampleVoltage(kChannelCount, model.screenTime(model.cursorOneFraction()))));
    model.configureMath(true, MathOperation::Add, 0, 1);

    open(model, MenuPage::Horizontal);
    edit(model, "Timebase", 1);
    model.configureMath(true, MathOperation::Fft, 0, 1);
    std::array<double, kFftMagnitudeBinCount> bins{};
    SpectrumAxis axis;
    assert(!model.fftMagnitudes(bins.data(), bins.size() - 1, axis));
    assert(model.fftMagnitudes(bins.data(), bins.size(), axis));
    assert(std::abs(axis.stepHz - 200000.0) < 1e-6 && axis.startHz == 0.0 && axis.decibelsPerDivision == 10.0);
    std::size_t peakBin = 1;
    for(std::size_t i = 2; i < bins.size(); ++i) {
        if(bins[i] > bins[peakBin]) {
            peakBin = i;
        }
    }
    assert(peakBin == 5 && bins[peakBin] > -14.0 && bins[peakBin] < -7.0);

    toolbar(model, ToolbarCommand::Zoom);
    model.setZoomWindow(0.6, 0.2);
    const auto& zoom = model.zoomState();
    assert(zoom.active && zoom.secondsPerDivision == model.zoomSecondsPerDivision());
    const double previousZoomScale = zoom.secondsPerDivision;
    assert(near(model.zoomScreenTime(0.0), model.screenTime(0.5)));
    assert(near(model.zoomScreenTime(1.0) - model.zoomScreenTime(0.0),
                10.0 * model.zoomSecondsPerDivision()));
    open(model, MenuPage::Horizontal);
    assert(tile(model, "Zoom timebase").kind == TileKind::Value);
    edit(model, "Zoom timebase", 1);
    assert(model.zoomSecondsPerDivision() > previousZoomScale);
    const double selectedWindowSeconds = model.zoomState().widthFraction * model.secondsPerDivision();
    assert(near(model.zoomScreenTime(1.0) - model.zoomScreenTime(0.0), 10.0 * selectedWindowSeconds));
    edit(model, "Timebase", 1);
    assert(near(model.zoomScreenTime(1.0) - model.zoomScreenTime(0.0),
                10.0 * model.zoomState().widthFraction * model.secondsPerDivision()));
}

void testBusDecodeAndSearch()
{
    using namespace freescope::dsp;
    ScopeModel model;
    const double defaultSample = model.sampleVoltage(0, 0.13e-6);
    assert(!model.busConfig().enabled);
    model.tickBus();
    assert(model.sampleVoltage(0, 0.13e-6) == defaultSample);
    struct Expected {
        ProtocolKind protocol;
        ProtocolEventType event;
        std::uint32_t value;
        std::uint32_t id;
    };
    constexpr std::array<Expected, 5> cases{{
        {ProtocolKind::Uart, ProtocolEventType::Data, 0xa6, 0},
        {ProtocolKind::I2c, ProtocolEventType::Address, 0x50, 0x50},
        {ProtocolKind::Spi, ProtocolEventType::Word, 0x96, 0},
        {ProtocolKind::Can, ProtocolEventType::Frame, 0x96a5, 0x123},
        {ProtocolKind::Lin, ProtocolEventType::Frame, 0x30313233, 0x12},
    }};
    for(const auto& expected : cases) {
        model.setBusProtocol(expected.protocol);
        auto config = model.busConfig();
        config.enabled = true;
        config.demo = true;
        config.autoBaud = expected.protocol == ProtocolKind::Uart || expected.protocol == ProtocolKind::Lin;
        assert(model.configureBus(config));
        assert(model.setTimebaseSecondsPerDivision(1e-3));
        model.tickBus();
        const auto* begin = model.busEvents().data();
        const auto* end = begin + model.busEventCount();
        const auto* found = std::find_if(begin, end, [&](const ProtocolEvent& event) {
            return event.type == expected.event && event.value == expected.value && event.id == expected.id;
        });
        assert(found != end && found->errorFlags == 0);
        assert(model.busEventTime(found->endSample) >= model.busEventTime(found->startSample));
        model.setBusEventPage(1000u);
        assert(model.busEventPage() + 1u == model.busEventPageCount());
    }

    ScopeModel deep;
    auto config = deep.busConfig();
    config.enabled = true;
    config.baudRate = 100000;
    config.searchMode = BusSearchMode::ValueOrId;
    config.searchValue = 0xa6;
    assert(deep.configureBus(config));
    constexpr std::size_t points = 10000000;
    static std::array<std::int16_t, points> samples;
    samples.fill(8192);
    constexpr std::size_t bitSamples = 16;
    const auto uart = [&](std::size_t start, unsigned value, bool goodStop) {
        for(unsigned bit = 0; bit < 10u; ++bit) {
            const bool high = bit == 0u ? false : bit == 9u ? goodStop : ((value >> (bit - 1u)) & 1u) != 0u;
            std::fill_n(samples.begin() + start + bitSamples * bit, bitSamples, high ? 8192 : -8192);
        }
    };
    constexpr std::size_t match = points - 800;
    constexpr std::size_t error = points - 400;
    uart(match, 0xa6, true);
    uart(error, 0x31, false);
    ExternalCaptureView capture;
    capture.channelCount = 1;
    capture.revision = 1;
    capture.channels[0] = {samples.data(), nullptr, points, 0, 1.6e6, 1.0 / 64.0, 0.0, {0, 1.0, 0.5, 0.5}};
    assert(deep.ingestExternalCapture(capture));
    const auto scan = [&] {
        assert(deep.startBusSearch());
        std::size_t ticks = 0;
        assert(!deep.busSearchMatch());
        while(deep.busSearchActive()) {
            const auto before = deep.busSearchPosition();
            deep.tickBus();
            assert(deep.busSearchPosition() > before);
            assert(deep.busSearchPosition() <= before + kBusSearchSamplesPerTick);
            assert(++ticks <= points / (kBusSearchSamplesPerTick / 2u) + 2u);
        }
        assert(ticks >= points / kBusSearchSamplesPerTick);
    };
    const auto allocations = gAllocationCount;
    gCountAllocations = true;
    scan();
    assert(deep.busSearchMatch() && deep.busSearchMatch()->startSample == static_cast<SampleIndex>(match));
    assert(near(deep.screenTime(0.5), deep.busEventTime(static_cast<SampleIndex>(match))));
    config.searchMode = BusSearchMode::Error;
    assert(deep.configureBus(config));
    scan();
    assert(deep.busSearchMatch() && deep.busSearchMatch()->startSample == static_cast<SampleIndex>(error));
    assert(deep.busSearchMatch()->errorFlags == FramingError);
    gCountAllocations = false;
    assert(gAllocationCount == allocations);
}

void testLiveBusDataRevision()
{
    using namespace freescope::dsp;
    for(const auto protocol : {ProtocolKind::Uart, ProtocolKind::I2c, ProtocolKind::Spi,
                               ProtocolKind::Can, ProtocolKind::Lin}) {
        ScopeModel model;
        model.setBusProtocol(protocol);
        auto config = model.busConfig();
        config.enabled = true;
        config.demo = true;
        assert(model.configureBus(config));
        assert(model.setTimebaseSecondsPerDivision(1e-3));
        auto capture = model.busDemoCapture();
        config.demo = false;
        assert(model.configureBus(config));
        const auto revision = model.revision();
        const auto initialBusRevision = model.busDataRevision();
        const auto tickCapture = [&] {
            ++capture.revision;
            assert(model.ingestExternalCapture(capture));
            model.tickBus();
            assert(model.revision() == revision);
        };

        const auto allocations = gAllocationCount;
        gCountAllocations = true;
        tickCapture();
        assert(model.busEventCount() != 0u);
        assert(model.busDataRevision() == initialBusRevision + 1u);
        for(unsigned frame = 0; frame < 4u; ++frame) {
            tickCapture();
            assert(model.busDataRevision() == initialBusRevision + 1u);
        }
        gCountAllocations = false;
        assert(gAllocationCount == allocations);

        model.setBusEventPage(model.busEventPageCount() - 1u);
        const auto pageRevision = model.revision();
        model.clearExternalCapture();
        model.tickBus();
        assert(model.busEventCount() == 0u && model.busEventPage() == 0u);
        assert(model.revision() == pageRevision);
        assert(model.busDataRevision() == initialBusRevision + 2u);
        model.tickBus();
        assert(model.busDataRevision() == initialBusRevision + 2u);
    }
}

void testMalformedBusCapture()
{
    ScopeModel model;
    model.setBusProtocol(dsp::ProtocolKind::I2c);
    auto config = model.busConfig();
    config.enabled = true;
    config.demo = true;
    assert(model.configureBus(config));
    auto capture = model.busDemoCapture();
    config.demo = false;
    assert(model.configureBus(config));
    assert(model.setTimebaseSecondsPerDivision(50e-6));

    const auto check = [&](const ExternalCaptureView& malformed) {
        assert(!model.ingestExternalCapture(malformed));
        assert(model.ingestExternalCapture(capture));
        model.tickBus();
        assert(model.busEventCount() != 0u);

        // Force malformed metadata past ingestion to exercise the decoder's own checks.
        auto& stored = const_cast<ExternalCaptureView&>(*model.externalCapture());
        stored = malformed;
        stored.revision = ++capture.revision;
        model.tickBus();
        assert(model.busEventCount() == 0u);
        assert(model.startBusSearch());
        model.tickBus();
        assert(model.busSearchExhausted() && !model.busSearchMatch() && model.busEventCount() == 0u);
        ++capture.revision;
    };

    auto malformed = capture;
    malformed.channels[0].samples = nullptr;
    check(malformed);
    malformed = capture;
    malformed.channels[1].samples = nullptr;
    check(malformed);
    for(double invalid : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                          std::numeric_limits<double>::quiet_NaN()}) {
        malformed = capture;
        malformed.channels[0].sampleRateHz = malformed.channels[1].sampleRateHz = invalid;
        check(malformed);
        assert(model.busEventTime(1) == 0.0);
        malformed = capture;
        malformed.channels[1].voltsPerCode = invalid;
        check(malformed);
    }
}

void testBusSettingsVersion()
{
    ScopeModel model;
    BusConfig config;
    config.enabled = true;
    config.protocol = dsp::ProtocolKind::Spi;
    config.sources = {3, 0, 2};
    config.sourceCount = 3;
    config.baudRate = 2000000;
    config.thresholdMv = 35.0f;
    config.hysteresisMv = 15.0f;
    config.samplePoint = 0.7f;
    config.polarity = 3;
    config.bitOrder = dsp::BitOrder::MsbFirst;
    config.displayFormat = 1;
    config.searchMode = BusSearchMode::ValueOrId;
    config.searchValue = 0x1a;
    config.autoBaud = true;
    config.demo = true;
    config.linLength = 3;
    assert(model.configureBus(config));
    model.setTriggerWindowLevels(-0.13, 0.17);
    std::array<std::uint8_t, kSettingsBufferCapacity> blob{};
    const auto size = model.saveSettings(blob.data(), blob.size());
    assert(size > 0 && blob[0] == 7);
    ScopeModel restored;
    assert(restored.loadSettings(blob.data(), size));
    assert(restored.busConfig() == config);

    // With no reference or analysis, the final prefix ends with the v5
    // reference metadata, analysis count, bus fields, v6 manualSampleRateIndex byte,
    // and v7 per-channel timebase + label positions (4 + 8 + 8 = 20 bytes).
    constexpr std::size_t busBytes = 31;
    constexpr std::size_t srateV6Bytes = 1;
    constexpr std::size_t v7Bytes = 4 + 8 + 8;
    constexpr std::size_t refV5Extension = 3 * sizeof(double) + 2;
    const auto setCrc = [&](std::size_t payloadSize) {
        std::uint32_t crc = 0xffffffffu;
        for(std::size_t i = 0; i < payloadSize; ++i) {
            crc ^= blob[i];
            for(unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1u) ^ ((crc & 1u) ? 0xedb88320u : 0u);
        }
        crc = ~crc;
        std::memcpy(blob.data() + payloadSize, &crc, sizeof(crc));
    };
    /* Strip v7 bytes -> valid v6 blob. */
    blob[0] = 6;
    const auto v6Payload = size - sizeof(std::uint32_t) - v7Bytes;
    setCrc(v6Payload);
    ScopeModel fromV6;
    assert(fromV6.loadSettings(blob.data(), v6Payload + sizeof(std::uint32_t)));
    assert(fromV6.busConfig() == config);
    /* Strip v6 manualSampleRateIndex byte -> valid v5 blob. */
    blob[0] = 5;
    const auto v5Payload = v6Payload - srateV6Bytes;
    setCrc(v5Payload);
    assert(restored.loadSettings(blob.data(), v5Payload + sizeof(std::uint32_t)));
    assert(restored.busConfig() == config && restored.manualSampleRateIndex() == 0U);
    const auto oldV5Payload = v5Payload - busBytes;
    setCrc(oldV5Payload);
    assert(restored.loadSettings(blob.data(), oldV5Payload + sizeof(std::uint32_t)));
    assert(restored.busConfig() == BusConfig{});
    const auto analysisOffset = oldV5Payload - sizeof(std::uint32_t);
    std::memmove(blob.data() + analysisOffset - refV5Extension, blob.data() + analysisOffset, sizeof(std::uint32_t));
    blob[0] = 4;
    const auto v4Payload = oldV5Payload - refV5Extension;
    setCrc(v4Payload);
    assert(restored.loadSettings(blob.data(), v4Payload + sizeof(std::uint32_t)));
    assert(restored.busConfig() == BusConfig{});
    assert(std::abs(restored.triggerLowerLevelVolts() - (-0.13)) < 1e-6);
}

void testClockedBusSearchAcrossChunks()
{
    using namespace freescope::dsp;
    for(const auto protocol : {ProtocolKind::I2c, ProtocolKind::Spi}) {
        ScopeModel model;
        model.setBusProtocol(protocol);
        auto config = model.busConfig();
        config.enabled = true;
        config.demo = true;
        assert(model.configureBus(config));
        const auto demo = model.busDemoCapture();
        constexpr auto chunk = kBusSearchSamplesPerTick;
        constexpr auto start = chunk - 96u;
        constexpr auto points = chunk + 1024u;
        static std::array<std::array<std::int16_t, points>, 2> lines;
        ExternalCaptureView capture;
        capture.channelCount = 2;
        capture.revision = 1;
        for(std::size_t role = 0; role < lines.size(); ++role) {
            const auto& line = demo.channels[role];
            lines[role].fill(line.samples[0]);
            std::copy_n(line.samples, line.sampleCount, lines[role].begin() + start);
            capture.channels[role] = line;
            capture.channels[role].samples = lines[role].data();
            capture.channels[role].sampleCount = points;
        }
        config.demo = false;
        config.searchValue = protocol == ProtocolKind::I2c ? 0x50u : 0x96u;
        config.searchMode = BusSearchMode::ValueOrId;
        assert(model.configureBus(config));
        assert(model.ingestExternalCapture(capture));
        assert(model.startBusSearch());
        model.tickBus();
        assert(model.busSearchActive() && model.busSearchPosition() == chunk);
        model.tickBus();
        assert(model.busSearchMatch() && model.busSearchMatch()->value == config.searchValue);
        assert(model.busSearchMatch()->startSample < static_cast<SampleIndex>(chunk));
        assert(model.startBusSearch());
        model.tickBus();
        assert(model.busSearchExhausted());
    }
}

void testSettingsSerializationAndCsv()
{
    ScopeModel model;
    model.configureMath(true, MathOperation::Subtract, 0, 1);
    model.addMeasurementItem(0, MeasurementType::Rms);
    model.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::AddCursor));
    model.setCursorFraction(0, 0.25);
    model.setCursorFraction(1, 0.75);
    model.configureTrigger(TriggerType::Edge, TriggerSlope::Falling, PulseCondition::Less,
                           1.2e-6, false);
    model.setAcquisitionMode(AcquisitionMode::Average, 16);
    model.setZoomWindow(0.55, 0.3);
    open(model, MenuPage::Settings);
    edit(model, "Waveform intensity", -10);
    edit(model, "Persistence");
    edit(model, "Grid intensity", 10);
    edit(model, "Trace style");
    assert(model.displaySettings().intensity == 90);
    assert(model.displaySettings().persistence == PersistenceMode::Short);
    assert(model.displaySettings().gridIntensity == 60);
    assert(model.displaySettings().traceStyle == TraceStyle::Dots);

    model.dispatch(UiAction::Force);
    model.dispatch(UiAction::Force);
    open(model, MenuPage::Acquisition);
    edit(model, "History frame", -1);
    const auto selectedHistory = model.historyIndex();

    open(model, MenuPage::SaveRecall);
    edit(model, "Slot 1", -1);
    assert(tile(model, "Slot 1").on);
    const double savedTriggerLevel = model.triggerLevelVolts();
    model.setTriggerLevelVolts(0.4);
    assert(model.triggerLevelVolts() == 0.4);

    std::array<std::uint8_t, kSettingsBufferCapacity> bytes{};
    const auto byteCount = model.saveSettings(bytes.data(), bytes.size());
    assert(byteCount > 0 && byteCount < bytes.size());
    ScopeModel restored;
    assert(restored.loadSettings(bytes.data(), byteCount));
    assert(restored.channels() == model.channels());
    assert(restored.selectedChannelIndex() == model.selectedChannelIndex());
    assert(restored.page() == model.page() && restored.menuOpen() == model.menuOpen());
    assert(restored.captureMode() == model.captureMode() && restored.isRunning() == model.isRunning());
    assert(restored.triggerSource() == model.triggerSource() && restored.triggerSlope() == model.triggerSlope());
    assert(restored.triggerType() == model.triggerType() && restored.triggerLevelVolts() == model.triggerLevelVolts());
    assert(restored.triggerRisingEdge() == model.triggerRisingEdge());
    assert(restored.triggerDelaySeconds() == model.triggerDelaySeconds());
    assert(restored.secondsPerDivision() == model.secondsPerDivision());
    assert(restored.horizontalPositionDivisions() == model.horizontalPositionDivisions());
    assert(restored.historyIndex() == model.historyIndex() && restored.historyIndex() == selectedHistory);
    assert(restored.measurements().frequencyHz == model.measurements().frequencyHz);
    assert(restored.measurements().peakToPeakVolts == model.measurements().peakToPeakVolts);
    assert(restored.measurements().rmsVolts == model.measurements().rmsVolts);
    assert(restored.measurements().meanVolts == model.measurements().meanVolts);
    for(std::size_t i = 0; i < 4; ++i) {
        assert(restored.measurementEnabled(i) == model.measurementEnabled(i));
    }
    assert(restored.spectrumEnabled() == model.spectrumEnabled());
    assert(restored.spectrumSpanHz() == model.spectrumSpanHz());
    assert(restored.spectrumWindow() == model.spectrumWindow());
    assert(restored.acquisitionMode() == model.acquisitionMode() && restored.averageCount() == model.averageCount());
    assert(restored.pulseCondition() == model.pulseCondition());
    assert(restored.pulseWidthSeconds() == model.pulseWidthSeconds());
    assert(restored.triggerNoiseReject() == model.triggerNoiseReject());
    assert(restored.cursorsEnabled() == model.cursorsEnabled() && restored.cursorOneFraction() == model.cursorOneFraction());
    assert(restored.cursorTwoFraction() == model.cursorTwoFraction());
    assert(restored.cursorYVolts(0) == model.cursorYVolts(0));
    assert(restored.cursorTracksWaveform() == model.cursorTracksWaveform());
    assert(restored.cursorTrackChannel() == model.cursorTrackChannel());
    assert(restored.mathEnabled() == model.mathEnabled() && restored.mathOperation() == model.mathOperation());
    assert(restored.mathSourceA() == model.mathSourceA() && restored.mathSourceB() == model.mathSourceB());
    assert(restored.zoomSecondsPerDivision() == model.zoomSecondsPerDivision());
    assert(restored.zoomScreenTime(0.3) == model.zoomScreenTime(0.3));
    assert(restored.screenTime(0.3) == model.screenTime(0.3));
    assert(restored.zoomState().active == model.zoomState().active);
    assert(restored.zoomState().centerFraction == model.zoomState().centerFraction);
    assert(restored.zoomState().widthFraction == model.zoomState().widthFraction);
    assert(restored.displaySettings() == model.displaySettings());
    assert(restored.measurementResults() == model.measurementResults());
    assert(restored.diagramSets().size() == model.diagramSets().size());
    for(std::size_t i = 0; i < model.diagramSets().size(); ++i) {
        assert(restored.diagramSets()[i] == model.diagramSets()[i]);
    }
    assert(restored.activeDiagramSet() == model.activeDiagramSet());
    assert(restored.signalCards().size() == model.signalCards().size());
    assert(restored.activators().size() == model.activators().size());
    assert(restored.navItems().size() == model.navItems().size());
    assert(restored.dialog().tiles.size() == model.dialog().tiles.size());
    for(std::size_t i = 0; i < model.signalCards().size(); ++i) {
        assert(restored.signalCards()[i].name == model.signalCards()[i].name);
        assert(restored.signalCards()[i].scale == model.signalCards()[i].scale);
        assert(restored.signalCards()[i].offset == model.signalCards()[i].offset);
        assert(restored.signalCards()[i].enabled == model.signalCards()[i].enabled);
        assert(restored.signalCards()[i].selected == model.signalCards()[i].selected);
        assert(restored.signalCards()[i].bandwidth == model.signalCards()[i].bandwidth);
        assert(restored.signalCards()[i].coupling == model.signalCards()[i].coupling);
    }
    for(std::size_t i = 0; i < model.activators().size(); ++i) {
        assert(restored.activators()[i].label == model.activators()[i].label);
        assert(restored.activators()[i].plus == model.activators()[i].plus);
        assert(restored.activators()[i].active == model.activators()[i].active);
    }
    for(std::size_t i = 0; i < model.navItems().size(); ++i) {
        assert(restored.navItems()[i].label == model.navItems()[i].label);
        assert(restored.navItems()[i].page == model.navItems()[i].page);
        assert(restored.navItems()[i].enabled == model.navItems()[i].enabled);
        assert(restored.navItems()[i].selected == model.navItems()[i].selected);
    }
    assert(restored.dialog().title == model.dialog().title);
    assert(restored.dialog().activeSection == model.dialog().activeSection);
    assert(restored.dialog().activeChannelTab == model.dialog().activeChannelTab);
    assert(restored.dialog().channelTabs.size() == model.dialog().channelTabs.size());
    assert(restored.dialog().channelTabEnabled.size() == model.dialog().channelTabEnabled.size());
    assert(restored.dialog().sections.size() == model.dialog().sections.size());
    for(std::size_t i = 0; i < model.dialog().channelTabs.size(); ++i) {
        assert(restored.dialog().channelTabs[i] == model.dialog().channelTabs[i]);
        assert(restored.dialog().channelTabEnabled[i] == model.dialog().channelTabEnabled[i]);
    }
    for(std::size_t i = 0; i < model.dialog().sections.size(); ++i) {
        assert(restored.dialog().sections[i] == model.dialog().sections[i]);
    }
    assert(restored.dialog().tiles.size() == model.dialog().tiles.size());
    for(std::size_t i = 0; i < model.dialog().tiles.size(); ++i) {
        assert(restored.dialog().tiles[i].title == model.dialog().tiles[i].title);
        assert(restored.dialog().tiles[i].value == model.dialog().tiles[i].value);
        assert(restored.dialog().tiles[i].kind == model.dialog().tiles[i].kind);
        assert(restored.dialog().tiles[i].on == model.dialog().tiles[i].on);
        assert(restored.dialog().tiles[i].enabled == model.dialog().tiles[i].enabled);
        assert(restored.dialog().tiles[i].column == model.dialog().tiles[i].column);
        assert(restored.dialog().tiles[i].row == model.dialog().tiles[i].row);
        assert(restored.dialog().tiles[i].columnSpan == model.dialog().tiles[i].columnSpan);
    }
    assert(restored.resultTable().visible == model.resultTable().visible);
    assert(restored.resultTable().title == model.resultTable().title);
    assert(restored.resultTable().cells.size() == model.resultTable().cells.size());
    for(std::size_t i = 0; i < model.resultTable().cells.size(); ++i) {
        assert(restored.resultTable().cells[i].first == model.resultTable().cells[i].first);
        assert(restored.resultTable().cells[i].second == model.resultTable().cells[i].second);
    }
    assert(restored.statusHeader().triggerState == model.statusHeader().triggerState);
    assert(restored.statusHeader().triggerMode == model.statusHeader().triggerMode);
    assert(restored.statusHeader().triggerType == model.statusHeader().triggerType);
    assert(restored.statusHeader().triggerLevel == model.statusHeader().triggerLevel);
    assert(restored.statusHeader().triggerSlope == model.statusHeader().triggerSlope);
    assert(restored.statusHeader().acquisitionMode == model.statusHeader().acquisitionMode);
    assert(restored.statusHeader().history == model.statusHeader().history);
    assert(restored.statusHeader().timePerDiv == model.statusHeader().timePerDiv);
    assert(restored.statusHeader().horizontalPos == model.statusHeader().horizontalPos);
    assert(restored.statusHeader().sampleRate == model.statusHeader().sampleRate);
    assert(restored.statusHeader().recordLength == model.statusHeader().recordLength);
    assert(restored.statusHeader().date.size() == model.statusHeader().date.size());
    assert(restored.statusHeader().time.size() == model.statusHeader().time.size());
    assert(restored.toolbarState(ToolbarCommand::Undo).enabled == model.toolbarState(ToolbarCommand::Undo).enabled);
    assert(restored.toolbarState(ToolbarCommand::Redo).enabled == model.toolbarState(ToolbarCommand::Redo).enabled);
    for(int command = static_cast<int>(ToolbarCommand::Undo);
        command <= static_cast<int>(ToolbarCommand::Settings); ++command) {
        const auto toolbarCommand = static_cast<ToolbarCommand>(command);
        assert(restored.toolbarState(toolbarCommand).enabled == model.toolbarState(toolbarCommand).enabled);
        assert(restored.toolbarState(toolbarCommand).active == model.toolbarState(toolbarCommand).active);
    }
    assert(tile(restored, "Slot 1").on == tile(model, "Slot 1").on);
    assert(std::abs(restored.sampleVoltage(0, 0.15e-6) - model.sampleVoltage(0, 0.15e-6)) < 1e-12);
    assert(restored.sampleVoltage(1, 0.15e-6) == model.sampleVoltage(1, 0.15e-6));
    assert(restored.displayDivisions(0, 0.1) == model.displayDivisions(0, 0.1));
    assert(restored.verticalTickLabel(0, 2) == model.verticalTickLabel(0, 2));
    assert(restored.horizontalTickLabel(3) == model.horizontalTickLabel(3));

    restored.setTriggerLevelVolts(-0.3);
    edit(restored, "Slot 1", 1);
    assert(restored.triggerLevelVolts() == savedTriggerLevel);

    bytes[byteCount / 2] ^= 0x80U;
    assert(!restored.loadSettings(bytes.data(), byteCount));

    CsvBuffer csv;
    assert(restored.exportCsv(0.0, 1e-9, 3, appendCsv, &csv));
    assert(std::string_view(csv.bytes, csv.size).find("Time (s),CH1 (V)") == 0);
    assert(std::string_view(csv.bytes, csv.size).find(",M1 (V)") != std::string_view::npos);
    assert(!restored.exportCsv(0.0, 0.0, 3, appendCsv, &csv));
}

void testNotificationsToastAndSaveRecallSlots()
{
    ScopeModel model;
    assert(model.notifications().empty());
    assert(model.unreadNotificationCount() == 0);
    assert(!model.toastState().visible);
    for(const auto& slot : model.saveRecallSlots()) assert(!slot.saved);

    model.dispatch(UiAction::AutoSetup);
    assert(model.notifications().back().text == "Autoset complete");
    assert(model.notifications().back().severity == NotificationSeverity::Info);
    assert(model.statusHeader().notificationCount == 1);
    assert(model.toastState().visible && near(model.toastState().remainingSeconds, 2.0));
    model.dispatch(UiAction::RunStop);
    model.advance(1.9);
    assert(model.toastState().visible);
    model.advance(0.11);
    assert(!model.toastState().visible && model.toastState().text.empty());

    open(model, MenuPage::SaveRecall);
    edit(model, "Slot 2", 1);
    assert(model.notifications().back().severity == NotificationSeverity::Warning);
    assert(model.notifications().back().text == "Selected slot is empty");
    assert(model.statusHeader().notificationSeverity == NotificationSeverity::Warning);
    model.markNotificationsRead();
    assert(model.unreadNotificationCount() == 0);
    assert(model.statusHeader().notificationCount == 0);

    edit(model, "Slot 2", -1);
    const auto& slots = model.saveRecallSlots();
    assert(slots[1].saved);
    assert(slots[1].summary.view().find("C1") != std::string_view::npos);
    assert(slots[1].summary.view().find("/div") != std::string_view::npos);
    const double savedPosition = model.horizontalPositionDivisions();
    model.setHorizontalPositionDivisions(savedPosition + 1.0);
    edit(model, "Slot 2", 1);
    assert(model.horizontalPositionDivisions() == savedPosition);
    assert(model.notifications().back().text == "Setup recalled");
    assert(model.toastState().visible);

    for(int index = 0; index < 20; ++index) model.dispatch(UiAction::AutoSetup);
    assert(model.notifications().size() == kNotificationCapacity);
    assert(model.unreadNotificationCount() == kNotificationCapacity);
    model.clearNotifications();
    assert(model.notifications().empty() && model.unreadNotificationCount() == 0);

    gAllocationCount = 0;
    gCountAllocations = true;
    for(int index = 0; index < 64; ++index) {
        model.dispatch(UiAction::AutoSetup);
        model.advance(0.033);
        (void)model.notifications();
        (void)model.unreadNotificationCount();
        (void)model.statusHeader();
        (void)model.toastState();
        (void)model.saveRecallSlots();
    }
    gCountAllocations = false;
    assert(gAllocationCount == 0);

    ScopeModel single;
    single.setTriggerLevelVolts(2.0);
    single.dispatch(UiAction::Single);
    assert(single.notifications().back().text == "Single trigger armed");
    single.advance(0.016);
    single.setTriggerLevelVolts(-0.1);
    single.advance(0.016);
    assert(!single.isRunning());
    assert(single.notifications().back().text == "Single trigger captured");

    std::array<std::uint8_t, kSettingsBufferCapacity> bytes{};
    const std::size_t byteCount = model.saveSettings(bytes.data(), bytes.size());
    assert(byteCount > 0);
    ScopeModel loaded;
    assert(loaded.loadSettings(bytes.data(), byteCount));
    assert(loaded.notifications().back().text == "Settings loaded");
    assert(!loaded.loadSettings(nullptr, 0));
    assert(loaded.notifications().back().severity == NotificationSeverity::Error);
    assert(loaded.notifications().back().text == "Settings load failed");
}

void testZeroAllocationsAndModelSize()
{
    ScopeModel model;
    model.configureMath(true, MathOperation::Add, 0, 1);
    model.addMeasurementItem(0, MeasurementType::Frequency);
    std::array<double, kFftMagnitudeBinCount> bins{};
    SpectrumAxis axis;
    (void)model.fftMagnitudes(bins.data(), bins.size(), axis);
    (void)model.statusHeader();
    (void)model.dialog();
    (void)model.signalCards();
    (void)model.navItems();
    (void)model.resultTable();
    (void)model.notifications();
    (void)model.unreadNotificationCount();
    (void)model.toastState();
    (void)model.saveRecallSlots();

    gAllocationCount = 0;
    gCountAllocations = true;
    constexpr std::array<MenuPage, 10> pages{
        MenuPage::Vertical, MenuPage::Horizontal, MenuPage::Trigger, MenuPage::Acquisition,
        MenuPage::Measurement, MenuPage::Cursor, MenuPage::Spectrum, MenuPage::Math,
        MenuPage::Settings, MenuPage::SaveRecall,
    };
    for(int iteration = 0; iteration < 1000; ++iteration) {
        model.dispatch(UiAction::SelectPage, static_cast<int>(pages[static_cast<std::size_t>(iteration) % pages.size()]));
        if(model.page() == MenuPage::Vertical) {
            model.dispatch(UiAction::SelectSection, (iteration / static_cast<int>(pages.size())) % 5);
        }
        model.advance(0.001);
        (void)model.channels();
        (void)model.selectedChannel();
        (void)model.selectedChannelIndex();
        (void)model.page();
        (void)model.captureMode();
        (void)model.isRunning();
        (void)model.triggerSource();
        (void)model.triggerRisingEdge();
        (void)model.triggerLevelVolts();
        (void)model.triggerDelaySeconds();
        (void)model.secondsPerDivision();
        (void)model.horizontalPositionDivisions();
        (void)model.cursorsEnabled();
        (void)model.cursorOneFraction();
        (void)model.cursorTwoFraction();
        (void)model.cursorYVolts(0);
        (void)model.spectrumEnabled();
        (void)model.spectrumSpanHz();
        (void)model.spectrumWindow();
        (void)model.historyIndex();
        (void)model.measurements();
        (void)model.measurementEnabled(0);
        (void)model.acquisitionMode();
        (void)model.averageCount();
        (void)model.triggerType();
        (void)model.triggerSlope();
        (void)model.pulseCondition();
        (void)model.pulseWidthSeconds();
        (void)model.triggerNoiseReject();
        (void)model.measurementResults();
        (void)model.cursorTracksWaveform();
        (void)model.cursorTrackChannel();
        (void)model.mathEnabled();
        (void)model.mathOperation();
        (void)model.mathSourceA();
        (void)model.mathSourceB();
        (void)model.zoomSecondsPerDivision();
        (void)model.zoomScreenTime(0.5);
        (void)model.displaySettings();
        (void)model.screenTime(0.5);
        (void)model.sampleVoltage(0, 0.5e-6);
        (void)model.sampleVoltage(kChannelCount, 0.5e-6);
        (void)model.displayDivisions(0, 0.1);
        (void)model.verticalTickLabel(0, 1);
        (void)model.horizontalTickLabel(5);
        (void)model.statusHeader();
        for(int command = 0; command <= static_cast<int>(ToolbarCommand::Settings); ++command) {
            (void)model.toolbarState(static_cast<ToolbarCommand>(command));
        }
        (void)model.signalCards();
        (void)model.activators();
        (void)model.diagramSets();
        (void)model.activeDiagramSet();
        (void)model.dialog();
        (void)model.navItems();
        (void)model.menuOpen();
        (void)model.revision();
        (void)model.waveformRevision();
        (void)model.resultTable();
        (void)model.zoomState();
        (void)model.notifications();
        (void)model.unreadNotificationCount();
        (void)model.toastState();
        (void)model.saveRecallSlots();
        (void)model.fftMagnitudes(bins.data(), bins.size(), axis);
    }
    gCountAllocations = false;
    assert(gAllocationCount == 0);
    std::fprintf(stderr, "sizeof(ScopeModel) = %zu bytes\n", sizeof(ScopeModel));
    assert(sizeof(ScopeModel) < 64U * 1024U);
}

void testUiAuditRegressions()
{
    /* 1. Geometry overlap check + Dropdown completeness across all 10 pages. */
    ScopeModel model;
    model.configureMath(true, MathOperation::Add, 0, 1);
    model.addMeasurementItem(0, MeasurementType::Frequency);
    model.addMeasurementItem(2, MeasurementType::Maximum);
    constexpr std::array<MenuPage, 10> pages{
        MenuPage::Vertical, MenuPage::Horizontal, MenuPage::Trigger, MenuPage::Acquisition,
        MenuPage::Measurement, MenuPage::Cursor, MenuPage::Spectrum, MenuPage::Math,
        MenuPage::Settings, MenuPage::SaveRecall,
    };
    for(const auto page : pages) {
        open(model, page);
        const int sectionCount = page == MenuPage::Vertical ? 5 : 1;
        for(int sec = 0; sec < sectionCount; ++sec) {
            if(page == MenuPage::Vertical) {
                model.dispatch(UiAction::SelectSection, sec);
            }
            const auto d = model.dialog();
            bool occupied[16][2]{};
            for(std::size_t i = 0; i < d.tiles.size(); ++i) {
                const auto& t = d.tiles[i];
                assert(t.row >= 0 && t.row < 16);
                assert(t.column >= 0 && t.column < 2);
                for(int c = t.column; c < std::min(2, t.column + t.columnSpan); ++c) {
                    assert(!occupied[t.row][c]);
                    occupied[t.row][c] = true;
                }
                if(t.kind == TileKind::Dropdown && t.enabled) {
                    const auto opts = model.dropdownOptions(static_cast<int>(i));
                    assert(opts.count >= 2 && opts.selected >= 0 &&
                           static_cast<std::size_t>(opts.selected) < opts.count);
                }
            }
        }
    }

    /* 2. Direct dropdown selection (Acquisition mode + 12-item Measurement Type). */
    open(model, MenuPage::Acquisition);
    const int acqIdx = tileIndex(model, "Acquisition mode");
    assert(model.dropdownOptions(acqIdx).count == 5);
    assert(model.selectDropdownOption(acqIdx, 3));
    assert(model.acquisitionMode() == AcquisitionMode::Average);
    assert(tile(model, "Average count").enabled);
    assert(model.selectDropdownOption(acqIdx, 0));
    assert(!tile(model, "Average count").enabled);

    open(model, MenuPage::Measurement);
    const int typeIdx = tileIndex(model, "Type");
    assert(model.dropdownOptions(typeIdx).count == 12);
    assert(model.selectDropdownOption(typeIdx, static_cast<int>(MeasurementType::DutyCycle)));
    assert(tile(model, "Type").value == "Duty cycle");

    /* 3. Selective measurement removal + Clear all. */
    assert(model.addMeasurementItem(2, MeasurementType::DutyCycle));
    assert(model.measurementResults().size() == 3);
    assert(model.removeMeasurementItem(1));
    assert(model.measurementResults().size() == 2);
    assert(model.measurementResults()[0].type == MeasurementType::Frequency);
    assert(model.measurementResults()[1].type == MeasurementType::DutyCycle);
    model.clearMeasurementItems();
    assert(model.measurementResults().empty());

    /* 4. Accurate asymmetric Pulse Max/Min/Duty & Invert & Math C1-C1. */
    ScopeModel meas;
    assert(meas.addMeasurementItem(2, MeasurementType::Maximum));
    assert(meas.addMeasurementItem(2, MeasurementType::Minimum));
    assert(meas.addMeasurementItem(2, MeasurementType::DutyCycle));
    assert(std::abs(meas.measurementResults()[0].current - 0.25) < 1e-6);
    assert(std::abs(meas.measurementResults()[1].current - (-0.0625)) < 1e-6);
    assert(std::abs(meas.measurementResults()[2].current - 0.22) < 1e-6);

    meas.configureMath(true, MathOperation::Subtract, 0, 0);
    assert(meas.addMeasurementItem(kChannelCount, MeasurementType::PeakToPeak));
    assert(meas.measurementResults().back().current < 1e-3);

    /* 5. Dynamic Trigger Level range at 5 V/div. */
    assert(meas.setChannelVoltsPerDivision(0, 5.0));
    meas.setTriggerLevelVolts(12.0);
    assert(std::abs(meas.triggerLevelVolts() - 12.0) < 1e-9);

    /* 6. ExternalCapture live measurement + resultTable/dialog refresh without revision bump. */
    ScopeModel live;
    std::array<std::int16_t, 512> pulseSamples{};
    for(std::size_t i = 0; i < pulseSamples.size(); ++i) {
        /* 4 cycles across 512 samples (128 samples/cycle), 25% duty: +800 mV high, -200 mV low. */
        const bool high = (i % 128) < 32;
        const double volts = high ? 0.8 : -0.2;
        pulseSamples[i] = static_cast<std::int16_t>(std::lround(volts / 0.01 * 256.0));
    }
    ExternalCaptureView ext{};
    ext.channelCount = 1;
    ext.triggerTimeSeconds = 0.0;
    ext.revision = 1;
    ext.channels[0].samples = pulseSamples.data();
    ext.channels[0].sampleCount = pulseSamples.size();
    ext.channels[0].sampleRateHz = 128.0e6; /* 1 MHz signal */
    ext.channels[0].voltsPerCode = 0.01;
    ext.channels[0].offsetVolts = 0.0;
    assert(live.ingestExternalCapture(ext));
    open(live, MenuPage::Measurement);
    assert(live.addMeasurementItem(0, MeasurementType::Maximum));
    assert(live.addMeasurementItem(0, MeasurementType::Minimum));
    assert(live.addMeasurementItem(0, MeasurementType::DutyCycle));
    assert(live.addMeasurementItem(0, MeasurementType::Frequency));
    assert(std::abs(live.measurementResults()[0].current - 0.8) < 0.02);
    assert(std::abs(live.measurementResults()[1].current - (-0.2)) < 0.02);
    assert(std::abs(live.measurementResults()[2].current - 0.25) < 0.03);
    assert(std::abs(live.measurementResults()[3].current - 1.0e6) < 2.0e4);

    /* Update live waveform without bumping UI revision; Measurement dialog must refresh! */
    for(auto& s : pulseSamples) {
        s = static_cast<std::int16_t>(std::lround(0.4 / 0.01 * 256.0));
    }
    ext.revision = 2;
    const auto revBefore = live.revision();
    assert(live.ingestExternalCapture(ext));
    assert(live.revision() == revBefore);
    assert(live.dialog().tiles[4].title == "+ Vpp & RMS");
    assert(live.dialog().tiles[5].title == "+ Freq / Rise / Duty");
    assert(live.dialog().tiles[6].value == "400 mV");

    /* 7. Phase B ergonomics: extended timebase (up to 500 ms/div), Y-cursor setter, numeric keypad API. */
    assert(live.setTimebaseSecondsPerDivision(500e-3));
    assert(std::abs(live.secondsPerDivision() - 500e-3) < 1e-9);
    assert(live.setTimebaseSecondsPerDivision(1e-6));
    live.setCursorYVolts(0, 0.35);
    assert(std::abs(live.cursorYVolts(0) - 0.35) < 1e-9);
    open(live, MenuPage::Trigger);
    const int lvlIdx = tileIndex(live, "Level");
    assert(live.tileUnitKind(lvlIdx) == ValueUnitKind::Voltage);
    assert(live.setTileNumericValue(lvlIdx, 0.42));
    assert(std::abs(live.triggerLevelVolts() - 0.42) < 1e-9);
    open(live, MenuPage::Horizontal);
    const int tbIdx = tileIndex(live, "Timebase");
    assert(live.tileUnitKind(tbIdx) == ValueUnitKind::Time);
    assert(live.setTileNumericValue(tbIdx, 20e-3));
    assert(std::abs(live.secondsPerDivision() - 20e-3) < 1e-9);
    toolbar(live, ToolbarCommand::Zoom);
    open(live, MenuPage::Horizontal);
    const int zwIdx = tileIndex(live, "Zoom window");
    assert(live.setTileNumericValue(zwIdx, 10.0)); /* 10% of 20 ms/div = 2 ms/div */
    assert(std::abs(live.zoomSecondsPerDivision() - 2e-3) < 1e-9);
    assert(live.setTileNumericValue(tbIdx, 100e-3)); /* 10% of 100 ms/div = 10 ms/div */
    assert(std::abs(live.zoomSecondsPerDivision() - 10e-3) < 1e-9);
    toolbar(live, ToolbarCommand::Zoom);
    /* Keypad Scale must also update scaleIndex so subsequent stepChannelScale steps from new value. */
    open(live, MenuPage::Vertical);
    const int scaleIdx = tileIndex(live, "Vertical scale");
    assert(live.setTileNumericValue(scaleIdx, 2.0));
    assert(std::abs(live.selectedChannel().voltsPerDivision - 2.0) < 1e-9);
    live.stepChannelScale(1);
    assert(std::abs(live.selectedChannel().voltsPerDivision - 5.0) < 1e-9);
    live.showInfoToast("Help toast test");
    assert(live.toastState().visible);

    /* 8. Phase C digital phosphor persistence & trace style APIs + Clear persistence tile. */
    open(live, MenuPage::Settings);
    assert(!tile(live, "Clear persistence").enabled);
    const std::uint32_t gen0 = live.persistenceGeneration();
    live.setPersistenceMode(PersistenceMode::Short);
    assert(live.displaySettings().persistence == PersistenceMode::Short);
    assert(live.persistenceGeneration() == gen0 + 1);
    assert(tile(live, "Clear persistence").enabled);
    live.setTraceStyle(TraceStyle::Dots);
    assert(live.displaySettings().traceStyle == TraceStyle::Dots);
    assert(live.persistenceGeneration() == gen0 + 2);
    const std::uint64_t wrev0 = live.waveformRevision();
    live.clearPersistence();
    assert(live.persistenceGeneration() == gen0 + 3);
    assert(live.waveformRevision() == wrev0 + 1);
    assert(live.toastState().visible && live.toastState().text == "Persistence cleared");
    live.setPersistenceMode(PersistenceMode::Off);
    assert(!tile(live, "Clear persistence").enabled);
}

void testSprint2SpectrumAndMath()
{
    ScopeModel model;
    /* 1. All 10 Math operations: numerical accuracy + overflow/zero-guard safety. */
    const double t = 0.123e-6;
    const double vA = model.sampleVoltage(0, t);
    const double vB = model.sampleVoltage(1, t);
    /* Multiply must scale by scaleA * scaleB (V^2/div) with V^2/mV^2 tick units. */
    model.configureMath(true, MathOperation::Multiply, 0, 1);
    const double sA = model.channels()[0].voltsPerDivision;
    const double sB = model.channels()[1].voltsPerDivision;
    assert(near(model.displayDivisions(kChannelCount, vA * vB), (vA * vB) / (sA * sB)));
    assert(model.verticalTickLabel(kChannelCount, 1).view().find("V^2") != std::string_view::npos);
    /* Kaiser ENBW must evaluate exact N (including 4096 and 16384), not cap at 1024. */
    const double enbw1k = spectrumWindowEnbwBins(SpectrumWindow::Kaiser, 1024);
    const double enbw16k = spectrumWindowEnbwBins(SpectrumWindow::Kaiser, 16384);
    assert(std::fabs(enbw1k - 1.66572481) < 1e-6 && std::fabs(enbw16k - 1.66572463) < 1e-6);

    model.configureMath(true, MathOperation::Divide, 0, 1);
    const double denom = std::fabs(vB) < 1e-6 ? (vB < 0.0 ? -1e-6 : 1e-6) : vB;
    assert(near(model.sampleVoltage(kChannelCount, t), std::clamp(vA / denom, -1e4, 1e4)));
    /* Zero-division saturation guard when Source B is GND coupled. */
    model.dispatch(UiAction::SelectChannel, 1);
    open(model, MenuPage::Vertical);
    edit(model, "Coupling", 2); /* DC -> GND */
    const double divGnd = model.sampleVoltage(kChannelCount, t);
    assert(std::isfinite(divGnd) && std::fabs(divGnd) <= 1e4 + 1e-9);
    edit(model, "Coupling", 1); /* GND -> DC */

    model.configureMath(true, MathOperation::Abs, 0, 1);
    assert(near(model.sampleVoltage(kChannelCount, t), std::fabs(vA)));
    model.configureMath(true, MathOperation::Sqrt, 0, 1);
    const double sqNeg = model.sampleVoltage(kChannelCount, 0.75e-6);
    assert(std::isfinite(sqNeg) && sqNeg >= 0.0);
    model.configureMath(true, MathOperation::Differentiate, 0, 1);
    assert(std::isfinite(model.sampleVoltage(kChannelCount, t)));
    model.configureMath(true, MathOperation::Integrate, 0, 1);
    assert(std::isfinite(model.sampleVoltage(kChannelCount, t)));
    /* Zero-mean periodic antiderivative of 1 MHz sine: opposite halves cancel cleanly. */
    assert(near(model.sampleVoltage(kChannelCount, 0.0) + model.sampleVoltage(kChannelCount, 0.5e-6), 0.0));

    /* 2. Unified Spectrum Analysis: 4096-pt Kaiser + harmonic peak table + ENBW metrics + averaging. */
    constexpr std::size_t kN = 4096;
    constexpr double kFs = 100e6;
    constexpr double kF1 = 3.012e6; // off-bin (bin ~123.37) to stress sub-bin interpolation
    constexpr double kAmp1 = 0.4;   // 0.4 Vpk = 0.28284 Vrms = -10.969 dBV
    constexpr double kAmp2 = 0.04;  // -20 dBc H2
    constexpr double kAmp3 = 0.01;  // -32 dBc H3
    static std::array<std::int16_t, kN> buf{};
    for(std::size_t i = 0; i < kN; ++i) {
        const double sec = static_cast<double>(i) / kFs;
        const double v = kAmp1 * std::sin(2.0 * 3.14159265358979323846 * kF1 * sec) +
                         kAmp2 * std::sin(2.0 * 3.14159265358979323846 * 2.0 * kF1 * sec) +
                         kAmp3 * std::sin(2.0 * 3.14159265358979323846 * 3.0 * kF1 * sec);
        buf[i] = static_cast<std::int16_t>(std::lround(v / (0.008 / 256.0)));
    }
    ExternalCaptureView ext{};
    ext.channelCount = 1;
    ext.revision = 1;
    ext.triggerTimeSeconds = static_cast<double>(kN / 2) / kFs;
    ext.channels[0].samples = buf.data();
    ext.channels[0].sampleCount = kN;
    ext.channels[0].sampleRateHz = kFs;
    ext.channels[0].voltsPerCode = 0.008;
    assert(model.ingestExternalCapture(ext));
    model.dispatch(UiAction::SelectChannel, 0);
    model.setSpectrumFftSize(SpectrumFftSize::Pts4096);
    model.setSpectrumWindow(SpectrumWindow::Kaiser);
    model.setSpectrumAvgMode(SpectrumAvgMode::Off);
    /* Expand Span to 20 MHz so H1 (3.012 MHz), H2 (6.024 MHz), H3 (9.036 MHz) are all visible. */
    open(model, MenuPage::Spectrum);
    edit(model, "Span", 3);

    SpectrumAnalysisResult spec{};
    assert(calculateSpectrumAnalysis(model, spec) && spec.valid && spec.metricsValid);
    assert(spec.fftSize == 4096);
    const double binHz = kFs / static_cast<double>(kN);
    assert(std::fabs(spec.fundHz - kF1) < 0.05 * binHz);
    const double expectedFundDbv = 20.0 * std::log10(kAmp1 / std::sqrt(2.0));
    assert(std::fabs(spec.fundDbv - expectedFundDbv) < 0.05);
    /* Analytical THD = 10*log10((0.04^2 + 0.01^2)/0.4^2) = -19.737 dB */
    assert(std::fabs(spec.thdDb - (-19.737)) < 0.35);
    /* Analytical SFDR = 20*log10(0.4/0.04) = 20.0 dB */
    assert(std::fabs(spec.sfdrDb - 20.0) < 0.25);
    assert(spec.peakCount >= 3);
    assert(spec.peaks[0].harmonicOrder == 1 && spec.peaks[1].harmonicOrder == 2 && spec.peaks[2].harmonicOrder == 3);

    /* 3. Spectrum RMS averaging advances on new waveformRevision and resets cleanly. */
    model.setSpectrumAvgMode(SpectrumAvgMode::Rms);
    assert(calculateSpectrumAnalysis(model, spec) && spec.averageCount == 1);
    /* Same waveformRevision must NOT double-count into average. */
    assert(calculateSpectrumAnalysis(model, spec) && spec.averageCount == 1);
    ext.revision = 2;
    assert(model.ingestExternalCapture(ext));
    assert(calculateSpectrumAnalysis(model, spec) && spec.averageCount == 2);
    model.resetSpectrumAverage();
    assert(calculateSpectrumAnalysis(model, spec) && spec.averageCount == 1);

    /* 4. v3 Settings round-trip preserves Sprint 2 spectrum & math fields. */
    model.setSpectrumFftSize(SpectrumFftSize::Pts16384);
    model.setSpectrumWindow(SpectrumWindow::Kaiser);
    model.setSpectrumAvgMode(SpectrumAvgMode::MaxHold);
    model.configureMath(true, MathOperation::Differentiate, 0, 2);
    std::array<std::uint8_t, 8192> saved{};
    const std::size_t bytes = model.saveSettings(saved.data(), saved.size());
    assert(bytes > 0);
    ScopeModel restored;
    assert(restored.loadSettings(saved.data(), bytes));
    assert(restored.spectrumFftSize() == SpectrumFftSize::Pts16384);
    assert(restored.spectrumWindow() == SpectrumWindow::Kaiser);
    assert(restored.spectrumAvgMode() == SpectrumAvgMode::MaxHold);
    assert(restored.mathEnabled() && restored.mathOperation() == MathOperation::Differentiate);
    assert(restored.mathSourceA() == 0 && restored.mathSourceB() == 2);
}

void testSprint3TriggersRollXyRefAndSinc()
{
    ScopeModel model;
    /* 1. Advanced Triggers: Runt, Window, SlewRate + dual-level tile gating. */
    model.setTriggerWindowLevels(-0.15, 0.25);
    assert(std::fabs(model.triggerLowerLevelVolts() - (-0.15)) < 1e-6 &&
           std::fabs(model.triggerUpperLevelVolts() - 0.25) < 1e-6);
    model.configureTrigger(TriggerType::Window, TriggerSlope::Rising, PulseCondition::Less, 0.5e-6, false);
    assert(model.triggerType() == TriggerType::Window && model.statusHeader().triggerType == "Window");
    open(model, MenuPage::Trigger);
    assert(tile(model, "Upper level").enabled && tile(model, "Lower level").enabled);
    assert(!tile(model, "Pulse width").enabled);
    model.configureTrigger(TriggerType::SlewRate, TriggerSlope::Rising, PulseCondition::Less, 0.5e-6, false);
    assert(tile(model, "Upper level").enabled && tile(model, "Delta time").enabled && !tile(model, "Level").enabled);
    model.configureTrigger(TriggerType::Edge, TriggerSlope::Rising, PulseCondition::Less, 0.5e-6, false);
    assert(!tile(model, "Upper level").enabled && !tile(model, "Lower level").enabled);

    /* 2. Auto Roll mode (>= 100 ms/div) + STOP freezes Roll. */
    assert(!model.rollModeActive());
    assert(model.setTimebaseSecondsPerDivision(100e-3));
    assert(model.rollModeActive() && model.statusHeader().triggerState == "Roll");
    model.dispatch(UiAction::RunStop);
    assert(!model.rollModeActive() && model.statusHeader().triggerState == "Stop");
    model.dispatch(UiAction::RunStop);
    assert(model.setTimebaseSecondsPerDivision(20e-9));

    /* 3. Fast-timebase (<= 50 ns/div) 8-tap Lanczos-4 sinc(x) reconstruction on external capture. */
    constexpr std::size_t kN = 128;
    constexpr double kFs = 250e6;
    constexpr double kFreq = 40e6; // fs / 6.25: piecewise linear has large peak sag, sinc(x) recovers peak!
    std::array<std::int16_t, kN> buf{};
    for(std::size_t i = 0; i < kN; ++i) {
        const double v = 0.4 * std::sin(2.0 * 3.14159265358979323846 * kFreq * (static_cast<double>(i) - 64.0) / kFs);
        buf[i] = static_cast<std::int16_t>(std::lround(v / (0.008 / 256.0)));
    }
    ExternalCaptureView ext{};
    ext.channelCount = 1;
    ext.revision = 1;
    ext.triggerTimeSeconds = 64.0 / kFs;
    ext.channels[0].samples = buf.data();
    ext.channels[0].sampleCount = kN;
    ext.channels[0].sampleRateHz = kFs;
    ext.channels[0].voltsPerCode = 0.008;
    assert(model.ingestExternalCapture(ext));
    /* Evaluate at fractional midpoint between two samples near a 40 MHz sine peak (t = 6.25 ns after trigger). */
    const double tMid = 0.25 / kFreq; // exact analytical peak = +0.4 V
    const double sincPeak = model.sampleVoltage(0, tMid);
    assert(std::fabs(sincPeak - 0.4) < 0.015); /* linear interp sags by ~0.048 V; sinc recovers within 0.015 V! */

    /* 4. Envelope mode, XY mode, and persistent Reference waveform (v4 save/load round-trip). */
    model.setAcquisitionMode(AcquisitionMode::Envelope, 4);
    assert(model.acquisitionMode() == AcquisitionMode::Envelope && model.statusHeader().acquisitionMode == "Envelope");
    model.setXyMode(true);
    assert(model.xyMode());
    model.captureRefWaveform();
    assert(model.refValid() && model.refEnabled() && model.activators()[1].active);
    const double refMid = model.sampleRefDivisions(0.5);
    model.configureTrigger(TriggerType::Runt, TriggerSlope::Rising, PulseCondition::Less, 0.5e-6, false);

    std::array<std::uint8_t, 8192> saved{};
    const std::size_t bytes = model.saveSettings(saved.data(), saved.size());
    assert(bytes > 0);
    ScopeModel restored;
    assert(restored.loadSettings(saved.data(), bytes));
    assert(restored.acquisitionMode() == AcquisitionMode::Envelope);
    assert(restored.triggerType() == TriggerType::Runt);
    assert(std::fabs(restored.triggerLowerLevelVolts() - (-0.15)) < 1e-6 &&
           std::fabs(restored.triggerUpperLevelVolts() - 0.25) < 1e-6);
    assert(restored.xyMode() && restored.refValid() && restored.refEnabled());
    assert(near(restored.sampleRefDivisions(0.5), refMid));

    restored.toggleRefWaveform();
    assert(!restored.refEnabled() && restored.refValid());
    restored.clearRefWaveform();
    assert(!restored.refValid() && !restored.refEnabled());

    /* 4b. Physical-coordinate Ref mapping + Codex regression tests:
           smooth zoom-in, zoom-out, V/div tracking, inverted+offsetVolts parity,
           alias-free external ADC full-bucket peak scan, and huge scale rejection! */
    ScopeModel refModel;
    assert(refModel.setChannelVoltsPerDivision(0, 0.2));
    assert(refModel.setTimebaseSecondsPerDivision(2.0e-6)); // CH1=1 MHz -> 20 cycles <= 32 -> smooth mode
    refModel.captureRefWaveform();
    assert(refModel.refValid() && !refModel.refPeakMode());
    const double peakAtCapture = refModel.sampleRefDivisions(0.5);
    /* Zoom in from 2 us/div to 500 ns/div (25% of span -> ~128 of 512 samples). */
    assert(refModel.setTimebaseSecondsPerDivision(500.0e-9));
    const auto zoomInSpan = refModel.refScreenSpan();
    assert(zoomInSpan.visible && near(zoomInSpan.x0Fraction, 0.0) && near(zoomInSpan.x1Fraction, 1.0));
    assert(std::fabs(zoomInSpan.coveredSamples - 128.0) < 2.0);
    assert(near(refModel.sampleRefDivisions(0.5), peakAtCapture));
    /* Change V/div from 200 mV/div to 500 mV/div: Ref scales proportionally by 0.2/0.5 = 0.4x! */
    assert(refModel.setChannelVoltsPerDivision(0, 0.5));
    assert(std::fabs(refModel.sampleRefDivisions(0.5) - peakAtCapture * 0.4) < 0.02);
    /* Capture at 2 us/div then zoom out to 10 us/div: Ref stays anchored to [0.4, 0.6] of screen width! */
    assert(refModel.setChannelVoltsPerDivision(0, 0.2));
    assert(refModel.setTimebaseSecondsPerDivision(2.0e-6));
    refModel.captureRefWaveform();
    assert(refModel.setTimebaseSecondsPerDivision(10.0e-6));
    const auto zoomOutSpan = refModel.refScreenSpan();
    assert(zoomOutSpan.visible && std::fabs(zoomOutSpan.x0Fraction - 0.4) < 1e-6 &&
           std::fabs(zoomOutSpan.x1Fraction - 0.6) < 1e-6);
    /* Exact boundary endpoints x0/x1 MUST resolve cleanly (no ULP rejection -> false zero drop!). */
    double bLo = 0.0, bHi = 0.0;
    assert(refModel.sampleRefScreenRange(zoomOutSpan.x0Fraction, zoomOutSpan.x0Fraction, bLo, bHi));
    assert(refModel.sampleRefScreenRange(zoomOutSpan.x1Fraction, zoomOutSpan.x1Fraction, bLo, bHi));
    /* Inverted channel + nonzero offsetVolts (+100 mV at 100 mV/div): Ref MUST match live displayDivisions! */
    ScopeModel invRefModel;
    assert(invRefModel.setChannelVoltsPerDivision(0, 0.1));
    open(invRefModel, MenuPage::Vertical);
    edit(invRefModel, "Offset", 1); // nonzero offsetVolts
    edit(invRefModel, "Invert channel", 1);
    assert(invRefModel.channels()[0].invert && std::fabs(invRefModel.channels()[0].offsetVolts) > 1e-6);
    invRefModel.captureRefWaveform();
    const double liveDivMid = invRefModel.displayDivisions(0, invRefModel.sampleVoltage(0, invRefModel.screenTime(0.5)));
    assert(std::fabs(invRefModel.sampleRefDivisions(0.5) - liveDivMid) < 0.01);
    /* Toggling live invert AFTER capture MUST keep Ref fixed in its captured orientation! */
    edit(invRefModel, "Invert channel", 1);
    assert(!invRefModel.channels()[0].invert);
    assert(std::fabs(invRefModel.sampleRefDivisions(0.5) - liveDivMid) < 0.01);
    /* External ADC alias-free full-bucket scan: 62-sample period sine across 256 buckets (~124 samples/bucket)
       MUST capture full peak-to-peak envelope without stride aliasing! */
    {
        ScopeModel extRefModel;
        assert(extRefModel.setChannelVoltsPerDivision(0, 0.2));
        assert(extRefModel.setTimebaseSecondsPerDivision(1.0e-3)); // 10 ms span
        constexpr std::size_t kExtN = 31744; // 256 * 124 samples
        static std::array<std::int16_t, kExtN> extBuf{};
        for(std::size_t k = 0; k < kExtN; ++k) {
            const double v = 0.4 * std::sin(2.0 * 3.14159265358979323846 * static_cast<double>(k) / 62.0);
            extBuf[k] = static_cast<std::int16_t>(std::lround((v / (2.0 / 256.0)) * 256.0));
        }
        ExternalCaptureView ev{};
        ev.channelCount = 1;
        ev.triggerTimeSeconds = 5.0e-3;
        ev.revision = 1;
        ev.channels[0].samples = extBuf.data();
        ev.channels[0].sampleCount = kExtN;
        ev.channels[0].sampleRateHz = static_cast<double>(kExtN) / 10.0e-3;
        ev.channels[0].voltsPerCode = 2.0 / 256.0;
        ev.channels[0].measurements = {ev.channels[0].sampleRateHz / 62.0, 0.8, 0.2828, 0.0};
        assert(extRefModel.ingestExternalCapture(ev));
        extRefModel.captureRefWaveform();
        assert(extRefModel.refValid() && extRefModel.refPeakMode());
        double eLo = 0.0, eHi = 0.0;
        assert(extRefModel.sampleRefScreenRange(0.45, 0.55, eLo, eHi));
        assert((eHi - eLo) > 3.9);

        /* Isolated glitch at index 100 (bucket 0) on flat 31,744-sample ADC record (freqHz == 0):
           MUST capture the transient AND point query in bucket 0 vs bucket 1 must stay localized! */
        extBuf.fill(0);
        extBuf[100] = static_cast<std::int16_t>(std::lround((0.6 / (2.0 / 256.0)) * 256.0)); // +0.60 V (+3 div)
        ev.revision = 2;
        ev.channels[0].measurements = {0.0, 0.6, 0.01, 0.0};
        assert(extRefModel.ingestExternalCapture(ev));
        extRefModel.captureRefWaveform();
        assert(extRefModel.refValid() && extRefModel.refPeakMode());
        double gLo0 = 0.0, gHi0 = 0.0, gLo1 = 0.0, gHi1 = 0.0;
        assert(extRefModel.sampleRefScreenRange(0.001, 0.001, gLo0, gHi0)); // strictly bucket 0
        assert(gHi0 > 2.9);
        assert(extRefModel.sampleRefScreenRange(0.005, 0.005, gLo1, gHi1)); // strictly bucket 1 (0.005 > 1/256)
        assert(std::fabs(gHi1) < 0.05);
    }
    /* Dense slow timebase in analytical simulator (1 ms/div -> >32 cycles): peak-envelope mode! */
    assert(refModel.setTimebaseSecondsPerDivision(1.0e-3));
    refModel.captureRefWaveform();
    assert(refModel.refValid() && refModel.refPeakMode());
    double envLo = 0.0, envHi = 0.0;
    assert(refModel.sampleRefScreenRange(0.45, 0.55, envLo, envHi));
    assert((envHi - envLo) > 2.0);

    /* 5. Codex R1 regression tests: exact analytical SlewRate/Runt/Window timestamps, NaN guard,
          10x->1x dual-threshold clamp safety, and cyclic Roll sample offset. */
    ScopeModel trigModel;
    open(trigModel, MenuPage::Trigger);
    edit(trigModel, "Mode", 1);
    assert(trigModel.captureMode() == CaptureMode::Normal);
    /* 1 MHz, 0.8 Vpp sine crossing -0.25 V to +0.25 V takes ~214.9 ns; 205 ns Less limit MUST reject! */
    trigModel.setTriggerWindowLevels(-0.25, 0.25);
    trigModel.configureTrigger(TriggerType::SlewRate, TriggerSlope::Rising, PulseCondition::Less, 205e-9, false);
    trigModel.advance(0.016);
    assert(trigModel.statusHeader().triggerState == "Ready");
    /* 225 ns Less limit MUST trigger! */
    trigModel.configureTrigger(TriggerType::SlewRate, TriggerSlope::Rising, PulseCondition::Less, 225e-9, false);
    trigModel.advance(0.016);
    assert(trigModel.statusHeader().triggerState == "Trig'd");
    /* Falling SlewRate also triggers with exact same duration! */
    trigModel.configureTrigger(TriggerType::SlewRate, TriggerSlope::Falling, PulseCondition::Less, 225e-9, false);
    trigModel.advance(0.016);
    assert(trigModel.statusHeader().triggerState == "Trig'd");
    /* NaN fraction on sampleRefDivisions returns 0.0 safely. */
    assert(near(trigModel.sampleRefDivisions(std::numeric_limits<double>::quiet_NaN()), 0.0));
    /* 10x -> 1x probe switch followed by editing upper threshold must not crash or invert bounds! */
    open(trigModel, MenuPage::Vertical);
    trigModel.dispatch(UiAction::SelectSection, 2);
    edit(trigModel, "Attenuation", 1); // 1x -> 10x
    trigModel.setTriggerWindowLevels(10.0, 12.0);
    edit(trigModel, "Attenuation", -1); // 10x -> 1x (2 V limit < 10 V lower level!)
    open(trigModel, MenuPage::Trigger);
    trigModel.configureTrigger(TriggerType::Window, TriggerSlope::Rising, PulseCondition::Greater, 200e-9, false);
    edit(trigModel, "Upper level", 1);
    assert(std::isfinite(trigModel.triggerUpperLevelVolts()));
    assert(trigModel.setTileNumericValue(tileIndex(trigModel, "Upper level"), 1.5));
    /* Cyclic Roll offset shifts sampleVoltage cleanly without returning zeros, even beyond record bounds! */
    assert(model.setTimebaseSecondsPerDivision(100e-3));
    ext.rollSampleOffset = 16;
    assert(model.ingestExternalCapture(ext));
    const double vRolled = model.sampleVoltage(0, 0.0);
    const double vPannedPastRecord = model.sampleVoltage(0, 2.0 * static_cast<double>(kN) / kFs);
    assert(std::fabs(vPannedPastRecord - vRolled) < 1e-6);
    model.setExternalRollSampleOffset(0);
    const double vUnrolled = model.sampleVoltage(0, 0.0);
    assert(std::fabs(vRolled - vUnrolled) > 0.05);

    /* Codex R2 regressions: Falling Runt rejects positive-only runt; discontinuous Pulse Window rejects empty interior! */
    ScopeModel r2Model;
    open(r2Model, MenuPage::Trigger);
    edit(r2Model, "Mode", 1); // Normal
    r2Model.setTriggerWindowLevels(0.10, 0.60);
    r2Model.configureTrigger(TriggerType::Runt, TriggerSlope::Falling, PulseCondition::Less, 200e-9, false);
    r2Model.advance(0.016);
    assert(r2Model.statusHeader().triggerState == "Ready");
    r2Model.setTriggerSource(2); // C3 Pulse: -0.0625 V to +0.25 V
    r2Model.setTriggerWindowLevels(0.00, 0.10);
    r2Model.configureTrigger(TriggerType::Window, TriggerSlope::Both, PulseCondition::Less, 200e-9, false);
    r2Model.advance(0.016);
    assert(r2Model.statusHeader().triggerState == "Ready");
}

void testStorageFilesDialogAndActions()
{
    ScopeModel model;
    struct Log {
        int png = 0, pdf = 0, refresh = 0, del = 0, copy = 0, policy = 0;
        std::string lastArg;
    } log;
    model.setStorageActionHandler(
        [](ScopeModel::StorageUiAction action, const char* arg, void* ctx) {
            auto* l = static_cast<Log*>(ctx);
            l->lastArg = (arg != nullptr) ? arg : "";
            switch(action) {
                case ScopeModel::StorageUiAction::SavePng: ++l->png; break;
                case ScopeModel::StorageUiAction::SavePdf: ++l->pdf; break;
                case ScopeModel::StorageUiAction::RefreshList: ++l->refresh; break;
                case ScopeModel::StorageUiAction::DeleteSelected: ++l->del; break;
                case ScopeModel::StorageUiAction::CopySelected: ++l->copy; break;
                case ScopeModel::StorageUiAction::PolicyChanged: ++l->policy; break;
            }
        },
        &log);

    ScopeModel::StorageFileItem items[2]{};
    items[0].path = "int:/\xE6\xB3\xA2\xE5\xBD\xA2.png";
    items[0].size = 12345;
    items[1].path = "sd:/Freescope/report.pdf";
    items[1].size = 54321;
    model.setStorageSnapshot(items, 2, true, "OK");

    open(model, MenuPage::SaveRecall);
    assert(model.dialog().sections.size() == 2);
    model.dispatch(UiAction::SelectSection, 1);
    assert(model.dialog().activeSection == 1);

    /* Action buttons & policy dropdown */
    model.dispatch(UiAction::TileActivate, tileIndex(model, "Save PNG"));
    assert(log.png == 1);
    model.dispatch(UiAction::TileActivate, tileIndex(model, "Save PDF"));
    assert(log.pdf == 1);
    model.dispatch(UiAction::TileActivate, tileIndex(model, "Refresh files"));
    assert(log.refresh == 1);

    const int locTile = tileIndex(model, "Save location");
    assert(model.selectDropdownOption(locTile, 1));
    assert(model.storageSavePolicy() == ScopeModel::StorageSavePolicy::InternalOnly && log.policy == 1);

    const int fileTile = tileIndex(model, "Files (int:/sd:)");
    const auto opts = model.dropdownOptions(fileTile);
    assert(opts.count == 2 && opts.labels[0] == "int:/\xE6\xB3\xA2\xE5\xBD\xA2.png" &&
           opts.labels[1] == "sd:/Freescope/report.pdf");
    assert(model.selectDropdownOption(fileTile, 1));
    assert(model.storageSelectedIndex() == 1);

    model.dispatch(UiAction::TileActivate, tileIndex(model, "Copy Int<->SD"));
    assert(log.copy == 1 && log.lastArg == "sd:/Freescope/report.pdf");
    model.dispatch(UiAction::TileActivate, tileIndex(model, "Delete file"));
    assert(log.del == 1 && log.lastArg == "sd:/Freescope/report.pdf");

    /* Truncated display paths must never be forwarded as raw filesystem targets */
    ScopeModel::StorageFileItem truncItem{};
    truncItem.path = "sd:/Freescope/very_long_name_truncated";
    truncItem.size = 100;
    truncItem.pathTruncated = true;
    log.lastArg = "sentinel";
    model.setStorageSnapshot(&truncItem, 1, true, "OK");
    model.dispatch(UiAction::TileActivate, tileIndex(model, "Delete file"));
    assert(log.del == 2 && log.lastArg.empty());
}

void testRound2SampleRateAutoRefAndI18n()
{
    /* 1. SIM-001: HMCAD1511 physical sample rate law across 1/2/3-4 active channels & all depths. */
    ScopeModel m;
    assert(near(m.maxAdcSampleRateHz(), 250.0e6)); // C1, C2, C3 enabled
    for(const auto depth : {MemoryDepth::Auto, MemoryDepth::Pts4k, MemoryDepth::Pts64k,
                            MemoryDepth::Pts1M, MemoryDepth::Pts10M}) {
        m.setMemoryDepth(depth);
        for(const double tb : {20e-9, 100e-9, 200e-9, 1e-6, 100e-6, 10e-3, 500e-3}) {
            assert(m.setTimebaseSecondsPerDivision(tb));
            const double fs = m.effectiveSampleRateHz();
            assert(fs >= 100.0 && fs <= 250.0e6 + 1.0);
        }
    }
    /* Turn off C3 -> 2 active channels -> max 500 MSa/s; turn off C2 -> 1 active channel -> max 1 GSa/s. */
    m.setMemoryDepth(MemoryDepth::Auto);
    assert(m.setTimebaseSecondsPerDivision(200e-9));
    m.dispatch(UiAction::ToggleChannel, 2); // C1+C2
    assert(near(m.maxAdcSampleRateHz(), 500.0e6));
    assert(m.statusHeader().sampleRate == "500 MSa/s");
    m.dispatch(UiAction::ToggleChannel, 1); // C1 only
    assert(near(m.maxAdcSampleRateHz(), 1.0e9));
    assert(m.statusHeader().sampleRate == "1 GSa/s");

    /* 2. SIM-002: Repeated AutoSet MUST be strictly idempotent (10x presses -> identical state). */
    ScopeModel autoM;
    autoM.dispatch(UiAction::SelectChannel, 3); // C4 is disabled by default -> must fallback to C1!
    autoM.dispatch(UiAction::AutoSetup);
    assert(autoM.selectedChannelIndex() == 0 && autoM.triggerSource() == 0);
    const double tb1 = autoM.secondsPerDivision();
    const double fs1 = autoM.effectiveSampleRateHz();
    const double trig1 = autoM.triggerLevelVolts();
    const double off1 = autoM.channels()[0].offsetVolts;
    for(int k = 0; k < 10; ++k) {
        autoM.dispatch(UiAction::AutoSetup);
        assert(near(autoM.secondsPerDivision(), tb1));
        assert(near(autoM.effectiveSampleRateHz(), fs1));
        assert(near(autoM.triggerLevelVolts(), trig1));
        assert(near(autoM.channels()[0].offsetVolts, off1));
    }

    /* 3. SIM-003: Math page opens cleanly even when Math is OFF. */
    ScopeModel mathM;
    assert(!mathM.mathEnabled());
    mathM.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Math));
    assert(mathM.menuOpen() && mathM.page() == MenuPage::Math);

    /* 4. SIM-004: Multi-channel Ref source (C1..C4 & M1) via Save/Recall dialog & API. */
    ScopeModel refM;
    refM.configureMath(true, MathOperation::Add, 0, 1);
    open(refM, MenuPage::SaveRecall);
    const int srcIdx = tileIndex(refM, "Ref source");
    const auto opts = refM.dropdownOptions(srcIdx);
    assert(opts.count == 5 && opts.labels[1] == "C2" && opts.labels[4] == "M1");
    assert(refM.selectDropdownOption(srcIdx, 2)); // C3
    assert(refM.refSource() == 2);
    assert(tileIndex(refM, "Capture Ref (C3)") >= 0);
    refM.dispatch(UiAction::TileActivate, tileIndex(refM, "Capture Ref (C3)"));
    assert(refM.refValid() && refM.refEnabled() && refM.refChannel() == 2);
    assert(refM.activators()[1].label == "Ref C3");
    /* Capture M1 as Ref too! */
    refM.captureRefWaveform(kChannelCount);
    assert(refM.refValid() && refM.refChannel() == kChannelCount && refM.activators()[1].label == "Ref M1");
    /* Reject M1 Ref when Math is FFT or disabled (no flat FFT or silent C4 clamp). */
    refM.clearRefWaveform();
    refM.setRefSource(kChannelCount);
    assert(refM.refSource() == kChannelCount);
    refM.configureMath(true, MathOperation::Fft, 0, 1);
    assert(refM.refSource() == 0);
    assert(refM.dropdownOptions(tileIndex(refM, "Ref source")).count == 4);
    assert(tileIndex(refM, "Capture Ref (C1)") >= 0);
    refM.captureRefWaveform(kChannelCount);
    assert(!refM.refValid());
    refM.configureMath(false, MathOperation::Add, 0, 1);
    refM.captureRefWaveform(kChannelCount);
    assert(!refM.refValid());
    /* Deleting Math via Toolbar Delete or Preset also resets refSource_ off M1. */
    refM.configureMath(true, MathOperation::Add, 0, 1);
    refM.setRefSource(kChannelCount);
    assert(refM.refSource() == kChannelCount);
    refM.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::Delete));
    assert(!refM.mathEnabled() && refM.refSource() == 0);
    refM.configureMath(true, MathOperation::Add, 0, 1);
    refM.setRefSource(kChannelCount);
    refM.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::Preset));
    assert(!refM.mathEnabled() && refM.refSource() == 0);

    /* 5. SIM-008: Language switching (English <-> Chinese) & persistence. */
    ScopeModel langM;
    assert(!langM.isChinese());
    open(langM, MenuPage::Settings);
    const int langIdx = tileIndex(langM, "Language");
    assert(langM.selectDropdownOption(langIdx, 1));
    assert(langM.isChinese());
    std::array<std::uint8_t, 8192> buf{};
    const std::size_t n = langM.saveSettings(buf.data(), buf.size());
    assert(n > 0);
    ScopeModel langRestored;
    assert(langRestored.loadSettings(buf.data(), n));
    assert(langRestored.isChinese());
}

void testRound3OfflineFftAndManualSampleRate()
{
    /* 1. Offline FFT points (1024/4096/16384) scale RBW 4x/16x and measure C1=1.000 MHz accurately at 200 ns/div. */
    ScopeModel m;
    assert(m.secondsPerDivision() == 200e-9);
    m.dispatch(UiAction::SelectChannel, 0);
    m.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::AddSpectrum));
    m.setSpectrumWindow(SpectrumWindow::Hann);

    m.setSpectrumFftSize(SpectrumFftSize::Pts1024);
    SpectrumAnalysisResult s1024{};
    assert(calculateSpectrumAnalysis(m, s1024) && s1024.valid && s1024.metricsValid);
    assert(s1024.fftSize == 1024U);
    assert(std::fabs(s1024.fundHz - 1.0e6) < 1500.0);
    assert(std::fabs(s1024.rbwHz - m.spectrumRbwHz()) < 1.0);

    m.setSpectrumFftSize(SpectrumFftSize::Pts4096);
    SpectrumAnalysisResult s4096{};
    assert(calculateSpectrumAnalysis(m, s4096) && s4096.valid && s4096.metricsValid);
    assert(s4096.fftSize == 4096U);
    assert(std::fabs(s4096.fundHz - 1.0e6) < 500.0);
    assert(std::fabs(s4096.rbwHz * 4.0 - s1024.rbwHz) < 5.0);
    assert(std::fabs(s4096.rbwHz - m.spectrumRbwHz()) < 1.0);

    m.setSpectrumFftSize(SpectrumFftSize::Pts16384);
    SpectrumAnalysisResult s16384{};
    assert(calculateSpectrumAnalysis(m, s16384) && s16384.valid && s16384.metricsValid);
    assert(s16384.fftSize == 16384U);
    assert(std::fabs(s16384.fundHz - 1.0e6) < 200.0);
    assert(std::fabs(s16384.rbwHz * 16.0 - s1024.rbwHz) < 5.0);

    /* 2. Manual sample rate control in Acquisition dialog + HMCAD1511 ceiling clamping + persistence. */
    assert(m.manualSampleRateIndex() == 0U);
    assert(m.effectiveSampleRateHz() == 250.0e6); /* 3 channels active -> 250 MSa/s */
    m.setManualSampleRateHz(1.0e9); /* Clamped to 250 MSa/s while 3 channels active */
    assert(m.manualSampleRateIndex() == 1U);
    assert(m.effectiveSampleRateHz() == 250.0e6);
    m.dispatch(UiAction::ToggleChannel, 1);
    m.dispatch(UiAction::ToggleChannel, 2); /* Only C1 active -> 1 GSa/s unlocked */
    assert(m.effectiveSampleRateHz() == 1.0e9);

    m.setManualSampleRateHz(5.0e6);
    assert(m.effectiveSampleRateHz() == 5.0e6);
    SpectrumAnalysisResult sLowFs{};
    assert(calculateSpectrumAnalysis(m, sLowFs) && sLowFs.valid);
    assert(sLowFs.sampleRateHz == 5.0e6);
    assert(sLowFs.rbwHz < s16384.rbwHz * 0.3);

    /* Settings v6 round-trip from Bus page preserves manualSampleRateIndex, extended Span & Bus page. */
    open(m, MenuPage::Spectrum);
    edit(m, "Span", 6); /* Step up to extended 125 MHz span */
    assert(m.spectrumSpanHz() > 10.0e6);
    open(m, MenuPage::Bus);
    std::array<std::uint8_t, 8192> buf{};
    const std::size_t n = m.saveSettings(buf.data(), buf.size());
    assert(n > 0);
    ScopeModel restored;
    assert(restored.loadSettings(buf.data(), n));
    assert(restored.page() == MenuPage::Bus);
    assert(restored.manualSampleRateIndex() == m.manualSampleRateIndex());
    assert(restored.effectiveSampleRateHz() == 5.0e6);
    assert(restored.spectrumSpanHz() == m.spectrumSpanHz());

    /* Overflow-safe Span / binHz clamping (ARM32 32-bit size_t safety: 125 MHz span at 100 Sa/s). */
    std::array<std::int16_t, 16384> lowRateBuf{};
    for(std::size_t i = 0; i < lowRateBuf.size(); ++i) {
        lowRateBuf[i] = static_cast<std::int16_t>(std::lround(10000.0 * std::sin(2.0 * 3.141592653589793 * 10.0 * static_cast<double>(i) / 100.0)));
    }
    ExternalCaptureView extLow{};
    extLow.channelCount = 1;
    extLow.revision = 42;
    extLow.channels[0].samples = lowRateBuf.data();
    extLow.channels[0].sampleCount = lowRateBuf.size();
    extLow.channels[0].sampleRateHz = 100.0;
    extLow.channels[0].voltsPerCode = 0.008;
    assert(restored.ingestExternalCapture(extLow));
    restored.setSpectrumFftSize(SpectrumFftSize::Pts16384);
    restored.setSpectrumSpanHz(125.0e6);
    SpectrumAnalysisResult sExtreme{};
    assert(calculateSpectrumAnalysis(restored, sExtreme) && sExtreme.valid && sExtreme.maxShownHz <= 50.0001);

    /* Band-limited offline anti-aliasing: 750 kHz C2 sampled at 500 kSa/s must not alias into in-band peak,
       even after Bus Demo was enabled and then Bus Decode turned off. */
    ScopeModel aaModel;
    auto busCfg = aaModel.busConfig();
    busCfg.demo = true;
    busCfg.enabled = false;
    aaModel.configureBus(busCfg);
    aaModel.dispatch(UiAction::SelectChannel, 1); /* C2 = 750 kHz */
    aaModel.setManualSampleRateHz(500.0e3);
    SpectrumAnalysisResult sAa{};
    assert(calculateSpectrumAnalysis(aaModel, sAa) && sAa.valid && !sAa.metricsValid);
}

void testRound4InvariancePerPaneTimebaseAndLabels()
{
    /* 1. Measurement & Math (M1) invariance across ALL 23 timebases and ALL 9 Y-scales + Offset/Position. */
    ScopeModel m;
    const std::array<double, 23> allTbs{
        20e-9, 50e-9, 100e-9, 200e-9, 500e-9, 1e-6, 2e-6, 5e-6, 10e-6, 20e-6, 50e-6, 100e-6,
        200e-6, 500e-6, 1e-3, 2e-3, 5e-3, 10e-3, 20e-3, 50e-3, 100e-3, 200e-3, 500e-3,
    };
    const std::array<double, 9> allScales{0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0};
    const std::array<MathOperation, 9> timeMathOps{
        MathOperation::Add, MathOperation::Subtract, MathOperation::Multiply, MathOperation::Invert,
        MathOperation::Divide, MathOperation::Abs, MathOperation::Sqrt,
        MathOperation::Differentiate, MathOperation::Integrate,
    };
    auto closeTo = [](double a, double b, double tol) {
        return std::abs(a - b) <= std::max(tol, tol * std::max(std::abs(a), std::abs(b)));
    };
    for(const MathOperation op : timeMathOps) {
        m.configureMath(true, op, 0, 1);
        assert(m.setTimebaseSecondsPerDivision(200e-9));
        const auto baseM1 = m.rawMeasurements(kChannelCount);
        const auto baseC1 = m.measurements();
        assert(std::isfinite(baseM1.peakToPeakVolts) && baseM1.peakToPeakVolts > 0.0);
        for(const double tb : allTbs) {
            assert(m.setTimebaseSecondsPerDivision(tb));
            const auto curC1 = m.measurements();
            const auto curM1 = m.rawMeasurements(kChannelCount);
            assert(closeTo(curC1.frequencyHz, baseC1.frequencyHz, 1e-6));
            assert(closeTo(curC1.peakToPeakVolts, baseC1.peakToPeakVolts, 1e-6));
            assert(closeTo(curC1.rmsVolts, baseC1.rmsVolts, 1e-6));
            assert(closeTo(curM1.peakToPeakVolts, baseM1.peakToPeakVolts, 1e-3));
            assert(closeTo(curM1.rmsVolts, baseM1.rmsVolts, 1e-3));
            assert(closeTo(curM1.frequencyHz, baseM1.frequencyHz, 1e-3));
        }
        assert(m.setTimebaseSecondsPerDivision(200e-9));
        for(const double vdiv : allScales) {
            assert(m.setChannelVoltsPerDivision(0, vdiv));
            m.setChannelOffsetDivisions(0, 1.5);
            m.setChannelOffsetVolts(0, 0.25);
            const auto curC1 = m.measurements();
            const auto curM1 = m.rawMeasurements(kChannelCount);
            assert(closeTo(curC1.peakToPeakVolts, baseC1.peakToPeakVolts, 1e-6));
            assert(closeTo(curC1.rmsVolts, baseC1.rmsVolts, 1e-6));
            assert(closeTo(curM1.peakToPeakVolts, baseM1.peakToPeakVolts, 1e-3));
            assert(closeTo(curM1.rmsVolts, baseM1.rmsVolts, 1e-3));
        }
        m.setChannelVoltsPerDivision(0, 0.1);
        m.setChannelOffsetDivisions(0, 0.0);
        m.setChannelOffsetVolts(0, 0.0);
    }
    /* Differentiate & Integrate vertical scale stays constant across Timebase changes. */
    m.configureMath(true, MathOperation::Differentiate, 0, 1);
    assert(m.setTimebaseSecondsPerDivision(200e-9));
    const double diffDivAt200ns = m.displayDivisions(kChannelCount, m.sampleVoltage(kChannelCount, 0.0));
    const auto diffTick200ns = m.verticalTickLabel(kChannelCount, 1);
    assert(m.setTimebaseSecondsPerDivision(100e-6));
    const double diffDivAt100us = m.displayDivisions(kChannelCount, m.sampleVoltage(kChannelCount, 0.0));
    const auto diffTick100us = m.verticalTickLabel(kChannelCount, 1);
    assert(closeTo(diffDivAt200ns, diffDivAt100us, 1e-6));
    assert(diffTick200ns == diffTick100us);

    /* 2. Authoritative measurements preserved on clipped/undersampled 1024-pt PC TCP external capture. */
    std::array<std::int16_t, 1024> clippedBuf{};
    for(std::size_t i = 0; i < clippedBuf.size(); ++i) {
        clippedBuf[i] = static_cast<std::int16_t>((i & 1U) ? 32000 : -32000); /* saturated display stream */
    }
    ExternalCaptureView extAuth{};
    extAuth.channelCount = 1;
    extAuth.revision = 99;
    extAuth.channels[0].samples = clippedBuf.data();
    extAuth.channels[0].sampleCount = clippedBuf.size();
    extAuth.channels[0].sampleRateHz = 1e6; /* deliberately aliased display rate */
    extAuth.channels[0].voltsPerCode = 0.0004; /* clipped to +/-50 mV */
    extAuth.channels[0].measurements = {123456.0, 0.800, 0.2828, 0.0};
    extAuth.channels[0].authoritativeMeasurements = true;
    ScopeModel tcpModel;
    assert(tcpModel.ingestExternalCapture(extAuth));
    const auto authM = tcpModel.measurements();
    assert(closeTo(authM.frequencyHz, 123456.0, 1.0));
    assert(closeTo(authM.peakToPeakVolts, 0.800, 1e-3));
    assert(closeTo(authM.rmsVolts, 0.2828, 1e-3));
    /* DC authoritative signal (Vpp == 0, Freq == 0) must NOT leak aliased display-stream values. */
    extAuth.revision = 100;
    extAuth.channels[0].measurements = {0.0, 0.0, 1.25, 1.25};
    assert(tcpModel.ingestExternalCapture(extAuth));
    const auto dcAuthM = tcpModel.measurements();
    assert(dcAuthM.frequencyHz == 0.0);
    assert(closeTo(dcAuthM.peakToPeakVolts, 0.0, 1e-6));
    assert(closeTo(dcAuthM.meanVolts, 1.25, 1e-3));
    assert(closeTo(dcAuthM.rmsVolts, 1.25, 1e-3));

    /* 3. Per-pane independent Timebase vs. Unified Overlay Timebase. */
    ScopeModel tb;
    assert(!tb.isUnifiedTimebaseMode()); /* Default 3-pane split: {C2}, {C3}, {C1} */
    tb.dispatch(UiAction::SelectChannel, 0);
    assert(tb.setTimebaseSecondsPerDivision(50e-9));
    assert(near(tb.channelSecondsPerDivision(0), 50e-9));
    assert(near(tb.channelSecondsPerDivision(1), 200e-9));
    assert(near(tb.channelSecondsPerDivision(2), 200e-9));
    assert(tb.hasMixedTimebases());
    assert(tb.horizontalTickLabelFor(0, 1) != tb.horizontalTickLabelFor(1, 1));
    /* Selecting C2 updates status timebase to C2's pane without polluting Undo stack. */
    tb.setChannelOffsetDivisions(0, 1.0);
    tb.dispatch(UiAction::SelectChannel, 1);
    assert(near(tb.secondsPerDivision(), 200e-9));
    toolbar(tb, ToolbarCommand::Undo);
    assert(near(tb.channels()[0].offsetDivisions, 0.0));
    /* Adding Overlay Diagram Set 2 and returning to Split Set 1 preserves Split per-pane timebases! */
    tb.dispatch(UiAction::AddDiagramSet);
    assert(tb.isUnifiedTimebaseMode());
    tb.dispatch(UiAction::SelectDiagramSet, 0);
    assert(!tb.isUnifiedTimebaseMode());
    assert(near(tb.channelSecondsPerDivision(0), 50e-9));
    assert(near(tb.channelSecondsPerDivision(1), 200e-9));
    tb.dispatch(UiAction::CloseDiagramSet, 1);
    /* Merge all active channels into 1 single Overlay pane -> Unified Timebase mode. */
    tb.dropChannel(1, 2, DropZone::Overlay);
    tb.dropChannel(2, 1, DropZone::Overlay);
    assert(tb.isUnifiedTimebaseMode());
    assert(!tb.hasMixedTimebases());
    assert(tb.setTimebaseSecondsPerDivision(1e-6));
    assert(near(tb.channelSecondsPerDivision(0), 1e-6));
    assert(near(tb.channelSecondsPerDivision(1), 1e-6));
    assert(near(tb.channelSecondsPerDivision(2), 1e-6));

    /* 4. Channel Label (with control-char sanitization) & Draggable Position + v7 save/load. */
    ScopeModel lbl;
    lbl.dispatch(UiAction::SelectChannel, 0);
    assert(lbl.setTimebaseSecondsPerDivision(50e-9));
    lbl.setChannelLabel(0, "CLK\r\n_1M");
    lbl.setChannelLabelPos(0, 420, 310);
    assert(lbl.channels()[0].label == "CLK_1M");
    assert(lbl.channelLabelPosX(0) == 420U && lbl.channelLabelPosY(0) == 310U);
    lbl.setChannelLabelPos(0, 10, 999);
    assert(lbl.channelLabelPosX(0) == 60U && lbl.channelLabelPosY(0) == 900U);
    lbl.setChannelLabelPos(0, 420, 310);
    std::array<std::uint8_t, 8192> buf{};
    const std::size_t n = lbl.saveSettings(buf.data(), buf.size());
    assert(n > 0);
    ScopeModel restored;
    assert(restored.loadSettings(buf.data(), n));
    assert(restored.channels()[0].label == "CLK_1M");
    assert(restored.channelLabelPosX(0) == 420U && restored.channelLabelPosY(0) == 310U);
    assert(near(restored.channelSecondsPerDivision(0), 50e-9));
    assert(near(restored.channelSecondsPerDivision(1), 200e-9));
}

void testRound5DdcFftAcqRangeAndHistory()
{
    /* 1. Deep-memory CIC-2 DDC FFT: 1 Mpts @ 1 GSa/s, 800 kHz sine, Span = 1 MHz, 16384 pts. */
    constexpr std::size_t kDeepN = 1048576U;
    constexpr double kFs = 1.0e9;
    constexpr double kF0 = 800.0e3;
    constexpr double kAmpV = 0.40;
    constexpr double kVpc = 0.0078125; /* 2.0 V / 256 */
    std::vector<std::int16_t> deepSamples(kDeepN);
    for(std::size_t i = 0; i < kDeepN; ++i) {
        const double t = static_cast<double>(i) / kFs;
        const double v = kAmpV * std::sin(2.0 * 3.14159265358979323846 * kF0 * t);
        deepSamples[i] = static_cast<std::int16_t>(std::lround((v / kVpc) * 256.0));
    }
    ScopeModel m;
    assert(near(m.channels()[2].voltsPerDivision, 0.2)); /* C3 startup scale fits 0.8 Vpp unclipped! */
    m.setSpectrumFftSize(SpectrumFftSize::Pts16384);
    m.setSpectrumWindow(SpectrumWindow::Hann);
    m.setSpectrumSpanIndex(3); /* 1 MHz span */
    ExternalCaptureView ext{};
    ext.channelCount = 1;
    ext.triggerTimeSeconds = static_cast<double>(kDeepN / 2U) / kFs;
    ext.revision = 501;
    ext.adcSampleRateHz = kFs;
    ext.channels[0].samples = deepSamples.data();
    ext.channels[0].sampleCount = kDeepN;
    ext.channels[0].sampleRateHz = kFs;
    ext.channels[0].voltsPerCode = kVpc;
    assert(m.ingestExternalCapture(ext));
    /* Decim = 64 -> fs_eff = 15.625 MSa/s -> Hann RBW = 1.5 * 15.625M / 16384 = 1430.5 Hz! */
    const double rbw = m.spectrumRbwHz();
    assert(rbw > 1200.0 && rbw < 1800.0);
    SpectrumAnalysisResult spec{};
    assert(calculateSpectrumAnalysis(m, spec) && spec.valid && spec.metricsValid);
    assert(std::fabs(spec.rbwHz - rbw) < 1.0);
    assert(std::fabs(spec.fundHz - kF0) < 200.0);
    const double expDbv = 20.0 * std::log10(kAmpV / std::sqrt(2.0));
    assert(std::fabs(spec.fundDbv - expDbv) < 0.05);

    /* 2. sampleExternalVoltageRange: PeakDetect catches narrow spike; HighRes smooths it. */
    std::array<std::int16_t, 2048> spikeBuf{};
    spikeBuf[1024] = static_cast<std::int16_t>(std::lround((0.60 / kVpc) * 256.0));
    ExternalCaptureView spExt{};
    spExt.channelCount = 1;
    spExt.triggerTimeSeconds = 1024.0 / 10.0e6;
    spExt.revision = 502;
    spExt.adcSampleRateHz = 10.0e6;
    spExt.channels[0].samples = spikeBuf.data();
    spExt.channels[0].sampleCount = spikeBuf.size();
    spExt.channels[0].sampleRateHz = 10.0e6;
    spExt.channels[0].voltsPerCode = kVpc;
    assert(m.ingestExternalCapture(spExt));
    m.setAcquisitionMode(AcquisitionMode::PeakDetect);
    double loV = 0.0, hiV = 0.0;
    assert(m.sampleExternalVoltageRange(0, -10.0e-6, 10.0e-6, loV, hiV));
    assert(hiV > 0.55 && std::fabs(loV) < 0.05);
    m.setAcquisitionMode(AcquisitionMode::HighRes);
    assert(m.sampleExternalVoltageRange(0, -10.0e-6, 10.0e-6, loV, hiV));
    assert(hiV < 0.05 && std::fabs(hiV - loV) < 1e-9);

    /* 3. Real-ADC External History ring hook scrubbing. */
    struct MockHist {
        std::uint64_t selected = 0;
    } mockHist{};
    m.setExternalHistoryHook(
        [](std::uint64_t idx, void* ctx) -> bool {
            static_cast<MockHist*>(ctx)->selected = idx;
            return true;
        },
        &mockHist);
    m.setExternalHistoryRange(1U, 6U, 6U);
    assert(m.historyIndex() == 6U);
    m.stepHistoryPublic(-2);
    assert(mockHist.selected == 4U);
    assert(m.historyIndex() == 4U);
    assert(!m.isRunning());
    m.setExternalHistoryHook(nullptr, nullptr);
}

} // namespace

int main()
{
    testTrigger();
    testAcquisitionHistory();
    testVertical();
    testDiagrams();
    testAnalysisAndPreset();
    testAxisAndOtherPages();
    testRevisionSemantics();
    testAcquisitionAndMeasurementFeatures();
    testCursorAutosetMathAndZoom();
    testSettingsSerializationAndCsv();
    testBusDecodeAndSearch();
    testLiveBusDataRevision();
    testMalformedBusCapture();
    testBusSettingsVersion();
    testClockedBusSearchAcrossChunks();
    testNotificationsToastAndSaveRecallSlots();
    testStorageFilesDialogAndActions();
    testZeroAllocationsAndModelSize();
    testUiAuditRegressions();
    testSprint2SpectrumAndMath();
    testSprint3TriggersRollXyRefAndSinc();
    testRound2SampleRateAutoRefAndI18n();
    testRound3OfflineFftAndManualSampleRate();
    testRound4InvariancePerPaneTimebaseAndLabels();
    testRound5DdcFftAcqRangeAndHistory();
    std::cout << "All ScopeModel tests passed.\n";
}
