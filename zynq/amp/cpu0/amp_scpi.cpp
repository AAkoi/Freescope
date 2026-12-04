#include "amp_cpu0_internal.hpp"

#include "bus_scpi.hpp"
#include "capture_pipeline.hpp"
#include "core_fft.hpp"
#include "deep_memory.hpp"
#include "scope_view.hpp"
#include "stm32_link_bridge.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace freescope::amp::cpu0 {

using namespace freescope::c4;

namespace {

bool setVerticalDropdown(std::size_t ch, int section, const char* tileTitle, int optionIndex)
{
    const bool wasOpen = model.menuOpen();
    const MenuPage prevPage = model.page();
    const std::size_t prevCh = model.selectedChannelIndex();
    model.dispatch(UiAction::SelectChannel, static_cast<int>(ch));
    model.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Vertical));
    model.dispatch(UiAction::SelectSection, section);
    bool ok = false;
    const auto& tiles = model.dialog().tiles;
    for (std::size_t i = 0u; i < tiles.size(); ++i) {
        if (tiles[i].title.view() == tileTitle) {
            ok = model.selectDropdownOption(static_cast<int>(i), optionIndex);
            break;
        }
    }
    if (prevCh != ch) model.dispatch(UiAction::SelectChannel, static_cast<int>(prevCh));
    if (wasOpen) model.dispatch(UiAction::SelectPage, static_cast<int>(prevPage));
    else if (model.menuOpen()) model.dispatch(UiAction::CloseMenu);
    return ok;
}

bool setVerticalInvert(std::size_t ch, bool requested)
{
    if (model.channels()[ch].invert == requested) return true;
    const bool wasOpen = model.menuOpen();
    const MenuPage prevPage = model.page();
    const std::size_t prevCh = model.selectedChannelIndex();
    model.dispatch(UiAction::SelectChannel, static_cast<int>(ch));
    model.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Vertical));
    model.dispatch(UiAction::SelectSection, 0);
    bool ok = false;
    const auto& tiles = model.dialog().tiles;
    for (std::size_t i = 0u; i < tiles.size(); ++i) {
        if (tiles[i].title.view() == "Invert channel") {
            model.dispatch(UiAction::TileActivate, static_cast<int>(i), 1);
            ok = true;
            break;
        }
    }
    if (prevCh != ch) model.dispatch(UiAction::SelectChannel, static_cast<int>(prevCh));
    if (wasOpen) model.dispatch(UiAction::SelectPage, static_cast<int>(prevPage));
    else if (model.menuOpen()) model.dispatch(UiAction::CloseMenu);
    return ok;
}

} // namespace

bool applyCommand(const char* command, char* response, std::size_t capacity)
{
    if (std::strncmp(command, "BUS:", 4u) == 0) {
        return freescope::amp::applyBusCommand(model, command, response, capacity);
    }
    if (std::strncmp(command, "LINK:", 5u) == 0 ||
        std::strncmp(command, "UI:KNOB ", 8u) == 0 ||
        std::strncmp(command, "UI:KEY ", 7u) == 0 ||
        std::strncmp(command, "UI:TOUCH ", 9u) == 0) {
        return stm32_link.handleCommand(model, command, response, capacity);
    }
    unsigned channel = 0u;
    double value = 0.0;
    char word[24]{};
    int consumed = 0;
    if (std::strcmp(command, "WAVES:BENCH") == 0) {
        runWavesBench(response, capacity);
        return true;
    }
    if (std::strcmp(command, "ACQ:HIST?") == 0) {
        std::snprintf(response, capacity, "%llu %llu %llu\n",
                      static_cast<unsigned long long>(model.historyIndex()),
                      static_cast<unsigned long long>(model.externalHistoryOldest()),
                      static_cast<unsigned long long>(model.externalHistoryLatest()));
        return true;
    }
    int histSteps = 0;
    if (std::sscanf(command, "ACQ:HIST %d%n", &histSteps, &consumed) == 1 && command[consumed] == '\0') {
        model.stepHistoryPublic(histSteps);
        std::snprintf(response, capacity, "%llu\n", static_cast<unsigned long long>(model.historyIndex()));
        return true;
    }
    if (std::sscanf(command, "CH%u:SCALE %lf%n", &channel, &value, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u) {
        static constexpr double kScales[] = {0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0};
        static constexpr double kProbeMults[4] = {1.0, 10.0, 100.0, 1000.0};
        const double probe = kProbeMults[std::clamp(model.channels()[channel - 1u].probeRatioIndex, 0, 3)];
        const double target = (value / 1000.0) / probe;
        for (double s : kScales) {
            if (std::fabs(s - target) <= s * 1e-4) return model.setChannelVoltsPerDivision(channel - 1u, s);
        }
        return model.setChannelVoltsPerDivision(channel - 1u, target);
    }
    if (std::sscanf(command, "CH%u:OFFSET %lf%n", &channel, &value, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u && std::isfinite(value)) {
        static constexpr double kProbeMults[4] = {1.0, 10.0, 100.0, 1000.0};
        const auto& st = model.channels()[channel - 1u];
        const double probe = kProbeMults[std::clamp(st.probeRatioIndex, 0, 3)];
        model.setChannelOffsetVolts(channel - 1u, 0.0);
        model.setChannelOffsetDivisions(channel - 1u, (value / 1000.0) / (st.voltsPerDivision * probe));
        return true;
    }
    if (std::sscanf(command, "CH%u:STATE %23s%n", &channel, word, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u) {
        bool requested = false;
        if (std::strcmp(word, "ON") == 0) requested = true;
        else if (std::strcmp(word, "OFF") == 0) requested = false;
        else { std::snprintf(response, capacity, "ERR invalid state\n"); return false; }
        const bool enabled = model.channels()[channel - 1u].enabled;
        if (requested == enabled) return true;
        model.dispatch(UiAction::ToggleChannel, static_cast<int>(channel - 1u));
        return true;
    }
    if (std::sscanf(command, "CH%u:COUP %23s%n", &channel, word, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u) {
        int opt = -1;
        if (std::strcmp(word, "DC") == 0) opt = 0;
        else if (std::strcmp(word, "AC") == 0) opt = 1;
        else if (std::strcmp(word, "GND") == 0) opt = 2;
        if (opt < 0) { std::snprintf(response, capacity, "ERR invalid coupling\n"); return false; }
        return setVerticalDropdown(channel - 1u, 0, "Coupling", opt);
    }
    if (std::sscanf(command, "CH%u:INV %23s%n", &channel, word, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u) {
        if (std::strcmp(word, "ON") == 0) return setVerticalInvert(channel - 1u, true);
        if (std::strcmp(word, "OFF") == 0) return setVerticalInvert(channel - 1u, false);
        std::snprintf(response, capacity, "ERR invalid invert\n");
        return false;
    }
    unsigned probeVal = 0u;
    if (std::sscanf(command, "CH%u:PROBE %u%n", &channel, &probeVal, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u) {
        int opt = probeVal == 1u ? 0 : probeVal == 10u ? 1 : probeVal == 100u ? 2 : probeVal == 1000u ? 3 : -1;
        if (opt < 0) { std::snprintf(response, capacity, "ERR invalid probe\n"); return false; }
        return setVerticalDropdown(channel - 1u, 2, "Attenuation", opt);
    }
    if (std::sscanf(command, "CH%u:TIM:SCALE %lf%n", &channel, &value, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u && std::isfinite(value)) {
        static constexpr double kTimebases[] = {
            20e-9, 50e-9, 100e-9, 200e-9, 500e-9, 1e-6,
            2e-6, 5e-6, 10e-6, 20e-6, 50e-6, 100e-6,
            200e-6, 500e-6, 1e-3, 2e-3, 5e-3, 10e-3,
            20e-3, 50e-3, 100e-3, 200e-3, 500e-3,
        };
        const double target = value * 1.0e-9;
        for (double tb : kTimebases) {
            if (std::fabs(tb - target) <= tb * 1e-4) {
                return model.setChannelTimebaseSecondsPerDivision(channel - 1u, tb);
            }
        }
        return model.setChannelTimebaseSecondsPerDivision(channel - 1u, target);
    }
    if (std::sscanf(command, "CH%u:LABEL%n", &channel, &consumed) == 1 &&
        channel >= 1u && channel <= 4u && (command[consumed] == '\0' || command[consumed] == ' ')) {
        const char* txt = command + consumed;
        if (*txt == ' ') ++txt;
        model.setChannelLabel(channel - 1u, txt);
        return true;
    }
    unsigned lx = 0u, ly = 0u;
    if (std::sscanf(command, "CH%u:LBLPOS %u %u%n", &channel, &lx, &ly, &consumed) == 3 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u) {
        lx = std::clamp(lx, 60u, 940u);
        ly = std::clamp(ly, 60u, 900u);
        model.setChannelLabelPos(channel - 1u, static_cast<std::uint16_t>(lx), static_cast<std::uint16_t>(ly));
        return true;
    }
    if (std::sscanf(command, "TIM:SCALE %lf%n", &value, &consumed) == 1 && command[consumed] == '\0') {
        static constexpr double kTimebases[] = {
            20e-9, 50e-9, 100e-9, 200e-9, 500e-9, 1e-6,
            2e-6, 5e-6, 10e-6, 20e-6, 50e-6, 100e-6,
            200e-6, 500e-6, 1e-3, 2e-3, 5e-3, 10e-3,
            20e-3, 50e-3, 100e-3, 200e-3, 500e-3,
        };
        const double target = value * 1.0e-9;
        for (double tb : kTimebases) {
            if (std::fabs(tb - target) <= tb * 1e-4) return model.setTimebaseSecondsPerDivision(tb);
        }
        return model.setTimebaseSecondsPerDivision(target);
    }
    if (std::sscanf(command, "TRIG:LEVEL %lf%n", &value, &consumed) == 1 &&
        command[consumed] == '\0' && std::isfinite(value)) {
        model.setTriggerLevelVolts(value / 1000.0);
        return true;
    }
    if (std::sscanf(command, "TRIG:SOUR %u%n", &channel, &consumed) == 1 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u) {
        model.setTriggerSource(channel - 1u);
        return true;
    }
    if (std::sscanf(command, "TRIG:EDGE %23s%n", word, &consumed) == 1 && command[consumed] == '\0') {
        TriggerSlope slope = model.triggerSlope();
        if (std::strcmp(word, "RISE") == 0) slope = TriggerSlope::Rising;
        else if (std::strcmp(word, "FALL") == 0) slope = TriggerSlope::Falling;
        else if (std::strcmp(word, "BOTH") == 0) slope = TriggerSlope::Both;
        else { std::snprintf(response, capacity, "ERR unsupported edge\n"); return false; }
        model.configureTrigger(model.triggerType(), slope, model.pulseCondition(),
                               model.pulseWidthSeconds(), model.triggerNoiseReject());
        return true;
    }
    if (std::strcmp(command, "ACQ:MODE RUN") == 0) {
        single_shot_armed = false;
        if (!model.isRunning()) model.dispatch(UiAction::RunStop);
        return true;
    }
    if (std::strcmp(command, "ACQ:MODE STOP") == 0) {
        single_shot_armed = false;
        if (model.isRunning()) model.dispatch(UiAction::RunStop);
        return true;
    }
    if (std::strcmp(command, "ACQ:MODE SINGLE") == 0) {
        single_shot_armed = true;
        single_armed_rev = deepMemoryPool().revision();
        deep_config_dirty = true;
        model.dispatch(UiAction::Single);
        return true;
    }
    if (std::strcmp(command, "ACQ:AUTO") == 0) {
        model.dispatch(UiAction::AutoSetup);
        return true;
    }
    if (std::strcmp(command, "UI:MENU OPEN") == 0) {
        if (!model.menuOpen()) model.dispatch(UiAction::ToggleMenu);
        return true;
    }
    if (std::strcmp(command, "UI:MENU TOGGLE") == 0) {
        if (model.menuOpen()) model.dispatch(UiAction::CloseMenu);
        else model.dispatch(UiAction::ToggleMenu);
        return true;
    }
    if (std::strcmp(command, "UI:MENU CLOSE") == 0) {
        if (model.menuOpen()) model.dispatch(UiAction::CloseMenu);
        return true;
    }
    if (std::strcmp(command, "UI:CURSOR ON") == 0 || std::strcmp(command, "UI:CURSOR OFF") == 0) {
        const bool requested = std::strcmp(command, "UI:CURSOR ON") == 0;
        const bool wasOpen = model.menuOpen();
        if (model.cursorsEnabled() != requested)
            model.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::AddCursor));
        if (!wasOpen && model.menuOpen()) model.dispatch(UiAction::CloseMenu);
        return true;
    }
    if (std::strcmp(command, "UI:ZOOM ON") == 0 || std::strcmp(command, "UI:ZOOM OFF") == 0) {
        const bool requested = std::strcmp(command, "UI:ZOOM ON") == 0;
        if (model.zoomState().active != requested)
            model.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::Zoom));
        return true;
    }
    if (std::strcmp(command, "UI:MEAS ON") == 0 || std::strcmp(command, "UI:MEAS OFF") == 0) {
        const bool requested = std::strcmp(command, "UI:MEAS ON") == 0;
        const bool wasOpen = model.menuOpen();
        if (requested) {
            if (!model.resultTable().visible)
                model.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::Measure));
        } else {
            model.clearMeasurementItems();
        }
        if (!wasOpen && model.menuOpen()) model.dispatch(UiAction::CloseMenu);
        return true;
    }
    if (std::strcmp(command, "UI:ARR OVERLAY") == 0) {
        for (std::size_t ch = 0u; ch < 4u; ++ch)
            if (model.channels()[ch].enabled) model.dropChannel(ch, 0u, DropZone::Overlay);
        return true;
    }
    if (std::strcmp(command, "UI:ARR AUTO") == 0) {
        bool first_kept = false;
        for (std::size_t ch = 0u; ch < 4u; ++ch) {
            if (!model.channels()[ch].enabled) continue;
            if (!first_kept) { first_kept = true; continue; }
            const auto& diagrams = model.diagramSets();
            const std::size_t active = model.activeDiagramSet();
            if (active < diagrams.size() && !diagrams[active].masks.empty()) {
                model.dropChannel(ch, diagrams[active].masks.size() - 1u, DropZone::Right);
            }
        }
        return true;
    }
    unsigned position = 0u;
    if (std::sscanf(command, "UI:CURX %u %u%n", &channel, &position, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 2u && position <= 1000u) {
        model.setCursorFraction(static_cast<int>(channel - 1u), static_cast<double>(position) / 1000.0);
        return true;
    }
    if (std::sscanf(command, "UI:PAGE %u%n", &channel, &consumed) == 1 &&
        command[consumed] == '\0' && channel <= static_cast<unsigned>(MenuPage::Bus)) {
        model.dispatch(UiAction::SelectPage, static_cast<int>(channel));
        return true;
    }
    if (std::sscanf(command, "UI:SELECT %u%n", &channel, &consumed) == 1 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u) {
        model.dispatch(UiAction::SelectChannel, static_cast<int>(channel - 1u));
        return true;
    }
    int ia = 0, ib = 0, ic = 0;
    if (std::sscanf(command, "UI:TB %d%n", &ia, &consumed) == 1 &&
        command[consumed] == '\0' && ia >= 0 && ia <= static_cast<int>(ToolbarCommand::Settings)) {
        model.dispatch(UiAction::Toolbar, ia);
        return true;
    }
    if (std::sscanf(command, "UI:TILE %d %d%n", &ia, &ib, &consumed) == 2 && command[consumed] == '\0') {
        model.dispatch(UiAction::TileActivate, ia, ib);
        return true;
    }
    if (std::sscanf(command, "UI:DROPOPT %d %d%n", &ia, &ib, &consumed) == 2 && command[consumed] == '\0') {
        return model.selectDropdownOption(ia, ib);
    }
    if (std::sscanf(command, "UI:TVAL %d %lf%n", &ia, &value, &consumed) == 2 &&
        command[consumed] == '\0' && std::isfinite(value)) {
        return model.setTileNumericValue(ia, value);
    }
    if (std::strncmp(command, "UI:TTEXT ", 9u) == 0) {
        int off = 0;
        if (std::sscanf(command + 9, "%d%n", &ia, &off) == 1) {
            const char* txt = command + 9 + off;
            if (*txt == ' ') ++txt;
            model.setTileText(ia, txt);
            return true;
        }
    }
    if (std::sscanf(command, "UI:SLIDER %d %d%n", &ia, &ib, &consumed) == 2 && command[consumed] == '\0') {
        model.setDisplayIntensity(ia != 0, ib);
        return true;
    }
    if (std::sscanf(command, "UI:SEC %d%n", &ia, &consumed) == 1 &&
        command[consumed] == '\0' && ia >= 0 && ia < 5) {
        model.dispatch(UiAction::SelectSection, ia);
        return true;
    }
    if (std::sscanf(command, "UI:KNOB %d%n", &ia, &consumed) == 1 && command[consumed] == '\0') {
        model.knobTurn(ia);
        return true;
    }
    if (std::sscanf(command, "UI:DROP %d %d %d%n", &ia, &ib, &ic, &consumed) == 3 &&
        command[consumed] == '\0' && ia >= 0 && ia <= 4 && ib >= 0 && ib < 4 && ic >= 0 && ic <= 4) {
        model.dropChannel(static_cast<std::size_t>(ia), static_cast<std::size_t>(ib), static_cast<DropZone>(ic));
        return true;
    }
    if (std::sscanf(command, "UI:HPOS %d%n", &ia, &consumed) == 1 && command[consumed] == '\0') {
        model.setHorizontalPositionDivisions(static_cast<double>(ia) / 1000.0);
        return true;
    }
    if (std::sscanf(command, "UI:VOFF %u %d%n", &channel, &ia, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u) {
        model.setChannelOffsetDivisions(static_cast<std::size_t>(channel - 1u), static_cast<double>(ia) / 1000.0);
        return true;
    }
    if (std::sscanf(command, "UI:STEP_TB %d%n", &ia, &consumed) == 1 && command[consumed] == '\0') {
        model.stepTimebasePublic(ia);
        return true;
    }
    if (std::sscanf(command, "UI:STEP_SC %u %d%n", &channel, &ia, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u) {
        model.dispatch(UiAction::SelectChannel, static_cast<int>(channel - 1u));
        model.stepChannelScale(ia);
        return true;
    }
    if (std::sscanf(command, "UI:CURY %u %lf%n", &channel, &value, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 2u && std::isfinite(value)) {
        model.setCursorYVolts(static_cast<int>(channel - 1u), value / 1000.0);
        return true;
    }
    if (std::sscanf(command, "UI:ZOOMWIN %d %d%n", &ia, &ib, &consumed) == 2 && command[consumed] == '\0') {
        model.setZoomWindow(static_cast<double>(ia) / 1000.0, static_cast<double>(ib) / 1000.0);
        return true;
    }
    if (std::strcmp(command, "UI:DSET ADD") == 0) {
        model.dispatch(UiAction::AddDiagramSet);
        return true;
    }
    if (std::sscanf(command, "UI:DSET SEL %d%n", &ia, &consumed) == 1 && command[consumed] == '\0' && ia >= 0) {
        model.dispatch(UiAction::SelectDiagramSet, ia);
        return true;
    }
    if (std::sscanf(command, "UI:DSET CLOSE %d%n", &ia, &consumed) == 1 && command[consumed] == '\0' && ia > 0) {
        model.dispatch(UiAction::CloseDiagramSet, ia);
        return true;
    }
    if (std::strcmp(command, "UI:INFO READ") == 0) {
        model.markNotificationsRead();
        return true;
    }
    if (std::strcmp(command, "UI:INFO CLEAR") == 0) {
        model.clearNotifications();
        return true;
    }
    if (std::strcmp(command, "UI:MATH ON") == 0) {
        if (!model.mathEnabled()) {
            model.configureMath(true, model.mathOperation(), model.mathSourceA(), model.mathSourceB());
        }
        model.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Math));
        return true;
    }
    if (std::strcmp(command, "UI:MATH OFF") == 0) {
        model.configureMath(false, model.mathOperation(), model.mathSourceA(), model.mathSourceB());
        return true;
    }
    if (std::sscanf(command, "UI:MATH OP %u%n", &channel, &consumed) == 1 &&
        command[consumed] == '\0' && channel <= 9u) {
        model.configureMath(model.mathEnabled(), static_cast<MathOperation>(channel),
                            model.mathSourceA(), model.mathSourceB());
        return true;
    }
    if (std::strcmp(command, "UI:HELP") == 0) {
        static constexpr const char* kHelp[11] = {
            "Vertical: tap values for keypad, drag C1-C4 cards to split/overlay panes",
            "Horizontal: wheel/drag pane for timebase & position, drag Zoom handles",
            "Trigger: drag right-edge T badge directly or tap Level for keypad",
            "Acquisition: Sample / PeakDetect / HighRes / Average + History frame",
            "Measurement: Add up to 8 live metrics, tap x to delete or Clear all",
            "Cursor: drag X1/X2 and Y1/Y2 directly on the active cursor pane",
            "Spectrum: live FFT in dBV on selected channel with adjustable Span",
            "Save/Recall: store up to 3 setups, manage files, and capture Ref C1-C4/M1",
            "Settings: Waveform/Grid intensity, Persistence, Trace style & Language",
            "Math: real-time Add/Sub/Mul/Div/Invert/FFT trace M1 on selected sources",
            "Bus: decode UART/I2C/SPI/CAN/LIN signals and search 10 Mpts records",
        };
        const int pIdx = std::clamp(static_cast<int>(model.page()), 0, 10);
        model.showInfoToast(kHelp[pIdx]);
        return true;
    }
    if (std::strcmp(command, "UI:LANG EN") == 0) {
        model.setLanguage("English");
        return true;
    }
    if (std::strcmp(command, "UI:LANG ZH") == 0) {
        model.setLanguage("Chinese");
        return true;
    }
    if (std::strcmp(command, "UI:STANDBY") == 0) {
        const bool wasRunning = model.isRunning();
        model.dispatch(UiAction::RunStop);
        model.showInfoToast(wasRunning ? "Standby: Acquisition paused" : "Acquisition resumed");
        return true;
    }
    if (std::strcmp(command, "DISP:PERS OFF") == 0) {
        model.setPersistenceMode(PersistenceMode::Off);
        return true;
    }
    if (std::strcmp(command, "DISP:PERS SHORT") == 0) {
        model.setPersistenceMode(PersistenceMode::Short);
        return true;
    }
    if (std::strcmp(command, "DISP:PERS INF") == 0) {
        model.setPersistenceMode(PersistenceMode::Infinite);
        return true;
    }
    if (std::strcmp(command, "DISP:PERS CLEAR") == 0) {
        model.clearPersistence();
        return true;
    }
    if (std::strcmp(command, "DISP:STYLE VEC") == 0) {
        model.setTraceStyle(TraceStyle::Vectors);
        return true;
    }
    if (std::strcmp(command, "DISP:STYLE DOTS") == 0) {
        model.setTraceStyle(TraceStyle::Dots);
        return true;
    }
    if (std::strcmp(command, "DISP:XY ON") == 0) {
        model.setXyMode(true);
        return true;
    }
    if (std::strcmp(command, "DISP:XY OFF") == 0) {
        model.setXyMode(false);
        return true;
    }
    if (std::strcmp(command, "UI:REF CAPTURE") == 0) {
        if (model.refSource() >= kChannelCount &&
            (!model.mathEnabled() || model.mathOperation() == MathOperation::Fft)) {
            std::snprintf(response, capacity, "ERR math waveform unavailable\n");
            return false;
        }
        model.captureRefWaveform();
        return true;
    }
    if (std::sscanf(command, "UI:REF CAPTURE %u%n", &channel, &consumed) == 1 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 5u) {
        if (channel == 5u && (!model.mathEnabled() || model.mathOperation() == MathOperation::Fft)) {
            std::snprintf(response, capacity, "ERR math waveform unavailable\n");
            return false;
        }
        model.captureRefWaveform(channel - 1u);
        return true;
    }
    if (std::sscanf(command, "UI:REF SOURCE %u%n", &channel, &consumed) == 1 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 5u) {
        if (channel == 5u && (!model.mathEnabled() || model.mathOperation() == MathOperation::Fft)) {
            std::snprintf(response, capacity, "ERR math waveform unavailable\n");
            return false;
        }
        model.setRefSource(channel - 1u);
        return true;
    }
    if (std::strcmp(command, "UI:REF TOGGLE") == 0) {
        model.toggleRefWaveform();
        return true;
    }
    if (std::strcmp(command, "UI:REF CLEAR") == 0) {
        model.clearRefWaveform();
        return true;
    }
    if (std::sscanf(command, "TRIG:TYPE %23s%n", word, &consumed) == 1 && command[consumed] == '\0') {
        TriggerType tt = TriggerType::Edge;
        if (std::strcmp(word, "EDGE") == 0) tt = TriggerType::Edge;
        else if (std::strcmp(word, "WIDTH") == 0) tt = TriggerType::PulseWidth;
        else if (std::strcmp(word, "RUNT") == 0) tt = TriggerType::Runt;
        else if (std::strcmp(word, "WINDOW") == 0) tt = TriggerType::Window;
        else if (std::strcmp(word, "SLEW") == 0) tt = TriggerType::SlewRate;
        else { std::snprintf(response, capacity, "ERR unsupported trig type\n"); return false; }
        model.configureTrigger(tt, model.triggerSlope(), model.pulseCondition(),
                               model.pulseWidthSeconds(), model.triggerNoiseReject());
        deep_config_dirty = true;
        return true;
    }
    if (std::sscanf(command, "ACQ:TYPE %23s%n", word, &consumed) == 1 && command[consumed] == '\0') {
        AcquisitionMode am = AcquisitionMode::Sample;
        if (std::strcmp(word, "SAMPLE") == 0) am = AcquisitionMode::Sample;
        else if (std::strcmp(word, "PEAK") == 0) am = AcquisitionMode::PeakDetect;
        else if (std::strcmp(word, "HIRES") == 0) am = AcquisitionMode::HighRes;
        else if (std::strcmp(word, "AVG") == 0) am = AcquisitionMode::Average;
        else if (std::strcmp(word, "ENV") == 0) am = AcquisitionMode::Envelope;
        else { std::snprintf(response, capacity, "ERR unsupported acq type\n"); return false; }
        model.setAcquisitionMode(am, model.averageCount());
        return true;
    }
    if (std::strcmp(command, "ACQ:MDEPTH?") == 0) {
        const auto& active = activeCaptureView();
        const std::size_t pts = active.channelCount > 0u ? active.channels[0].sampleCount : 0u;
        const unsigned long fs = active.channelCount > 0u
            ? static_cast<unsigned long>(std::llround(active.channels[0].sampleRateHz)) : 0ul;
        const unsigned busy = deepMemoryPool().captureInProgress() ? 1u : 0u;
        std::snprintf(response, capacity, "%lu %lu %u\n", static_cast<unsigned long>(pts), fs, busy);
        return true;
    }
    if (std::sscanf(command, "ACQ:MDEPTH %23s%n", word, &consumed) == 1 && command[consumed] == '\0') {
        if (std::strcmp(word, "AUTO") == 0) model.setMemoryDepth(MemoryDepth::Auto);
        else if (std::strcmp(word, "4K") == 0) model.setMemoryDepth(MemoryDepth::Pts4k);
        else if (std::strcmp(word, "64K") == 0) model.setMemoryDepth(MemoryDepth::Pts64k);
        else if (std::strcmp(word, "1M") == 0) model.setMemoryDepth(MemoryDepth::Pts1M);
        else if (std::strcmp(word, "10M") == 0) model.setMemoryDepth(MemoryDepth::Pts10M);
        else { std::snprintf(response, capacity, "ERR unsupported mdepth\n"); return false; }
        /* Never synchronously block SCPI or destroy a stopped capture: mark dirty for next RUN/SINGLE. */
        deep_config_dirty = true;
        return true;
    }
    if (std::strcmp(command, "ACQ:SRATE AUTO") == 0) {
        model.setManualSampleRateIndex(0u);
        deep_config_dirty = true;
        return true;
    }
    if (std::sscanf(command, "ACQ:SRATE %lf%n", &value, &consumed) == 1 &&
        command[consumed] == '\0' && std::isfinite(value) && value >= 0.0) {
        model.setManualSampleRateHz(value);
        deep_config_dirty = true;
        return true;
    }
    if (std::sscanf(command, "SPEC:POINTS %23s%n", word, &consumed) == 1 && command[consumed] == '\0') {
        if (std::strcmp(word, "1024") == 0) model.setSpectrumFftSize(SpectrumFftSize::Pts1024);
        else if (std::strcmp(word, "4096") == 0) model.setSpectrumFftSize(SpectrumFftSize::Pts4096);
        else if (std::strcmp(word, "16384") == 0) model.setSpectrumFftSize(SpectrumFftSize::Pts16384);
        else { std::snprintf(response, capacity, "ERR unsupported fft points\n"); return false; }
        return true;
    }
    if (std::sscanf(command, "SPEC:AVG %23s%n", word, &consumed) == 1 && command[consumed] == '\0') {
        if (std::strcmp(word, "OFF") == 0) model.setSpectrumAvgMode(SpectrumAvgMode::Off);
        else if (std::strcmp(word, "RMS") == 0) model.setSpectrumAvgMode(SpectrumAvgMode::Rms);
        else if (std::strcmp(word, "MAX") == 0) model.setSpectrumAvgMode(SpectrumAvgMode::MaxHold);
        else if (std::strcmp(word, "MIN") == 0) model.setSpectrumAvgMode(SpectrumAvgMode::MinHold);
        else { std::snprintf(response, capacity, "ERR unsupported spec avg\n"); return false; }
        return true;
    }
    if (std::sscanf(command, "SPEC:WIN %23s%n", word, &consumed) == 1 && command[consumed] == '\0') {
        if (std::strcmp(word, "HANN") == 0) model.setSpectrumWindow(SpectrumWindow::Hann);
        else if (std::strcmp(word, "HAMMING") == 0) model.setSpectrumWindow(SpectrumWindow::Hamming);
        else if (std::strcmp(word, "RECT") == 0) model.setSpectrumWindow(SpectrumWindow::Rectangular);
        else if (std::strcmp(word, "BLACKMAN") == 0) model.setSpectrumWindow(SpectrumWindow::Blackman);
        else if (std::strcmp(word, "BH4") == 0) model.setSpectrumWindow(SpectrumWindow::BlackmanHarris);
        else if (std::strcmp(word, "FLATTOP") == 0) model.setSpectrumWindow(SpectrumWindow::FlatTop);
        else if (std::strcmp(word, "KAISER") == 0) model.setSpectrumWindow(SpectrumWindow::Kaiser);
        else { std::snprintf(response, capacity, "ERR unsupported spec win\n"); return false; }
        return true;
    }
    if (std::sscanf(command, "SPEC:SPAN %lf%n", &value, &consumed) == 1 &&
        command[consumed] == '\0' && std::isfinite(value) && value > 0.0) {
        model.setSpectrumSpanHz(value);
        return true;
    }
    if (std::strcmp(command, "SPEC:RESET") == 0) {
        model.resetSpectrumAverage();
        return true;
    }
    if (std::strcmp(command, "SPEC:DATA?") == 0) {
        static SpectrumAnalysisResult scpiSpec{};
        if (!calculateSpectrumAnalysis(model, scpiSpec) || !scpiSpec.valid) {
            std::snprintf(response, capacity, "ERR spectrum unavailable\n");
            return false;
        }
        std::snprintf(response, capacity, "%u %.1f %.2f %.2f %.2f %.2f %.2f %.1f\n",
                      static_cast<unsigned>(scpiSpec.fftSize), scpiSpec.fundHz, scpiSpec.fundDbv,
                      scpiSpec.thdDb, scpiSpec.snrDb, scpiSpec.sfdrDb, scpiSpec.enob, scpiSpec.rbwHz);
        return true;
    }
    unsigned intensityVal = 0u;
    if (std::sscanf(command, "DISP:INT %u%n", &intensityVal, &consumed) == 1 &&
        command[consumed] == '\0' && intensityVal <= 100u) {
        model.setDisplayIntensity(false, static_cast<int>(intensityVal));
        return true;
    }
    std::snprintf(response, capacity, "ERR unsupported command\n");
    return false;
}

} // namespace freescope::amp::cpu0
