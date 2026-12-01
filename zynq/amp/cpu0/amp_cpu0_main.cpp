#include "amp_ipc.h"
#include "capture_pipeline.hpp"
#include "c4_port.hpp"
#include "rgb565_waveform.hpp"
#include "scope_model.hpp"
#include "scope_view.hpp"
#include "ui_theme.hpp"

extern "C" {
#include "FreeRTOS.h"
#include "task.h"
#include "cache.h"
#include "timer.h"
}

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

extern "C" void amp_cpu0_teardown_park(void);

using namespace freescope;
using namespace freescope::c4;
constexpr std::uint32_t kWidth = 2160u;
constexpr std::uint32_t kHeight = 1080u;
constexpr std::size_t kPixels = static_cast<std::size_t>(kWidth) * kHeight;
constexpr std::uintptr_t kFramebufferAddress = 0x10000000u;
constexpr std::uintptr_t kBackgroundAddress = 0x10500000u;
constexpr std::uintptr_t kRleAddress = 0x11000000u;
constexpr std::size_t kRleCapacityBytes = 0x00800000u;
constexpr std::uintptr_t kTelemetryAddress = 0x00020000u;
constexpr std::uint32_t kTimerControl = 0xF8F00608u;
constexpr std::uint32_t kGicDControl = 0xF8F01000u;
constexpr std::uint32_t kGicCControl = 0xF8F00100u;

auto* const ipc = reinterpret_cast<volatile FreescopeAmpIpc*>(0x0F000000u);
auto* const ocm_status = reinterpret_cast<volatile FreescopeAmpStatus*>(kTelemetryAddress);
auto* const framebuffer = reinterpret_cast<std::uint16_t*>(kFramebufferAddress);
auto* const background = reinterpret_cast<std::uint16_t*>(kBackgroundAddress);
ScopeModel model;
ScopeView* view;
Rgb565WaveformRenderer renderer;
std::uint32_t capture_index;
std::uint32_t frame_durations[128];
std::uint32_t frame_duration_count;
std::uint32_t last_model_revision;
std::uint32_t last_waveform_revision;
StaticTask_t idle_tcb;
StackType_t idle_stack[configMINIMAL_STACK_SIZE];

inline std::uint32_t readRegister(std::uintptr_t address)
{
    return *reinterpret_cast<volatile std::uint32_t*>(address);
}

inline void writeRegister(std::uintptr_t address, std::uint32_t value)
{
    *reinterpret_cast<volatile std::uint32_t*>(address) = value;
}

inline std::uint32_t readSctlr()
{
    std::uint32_t value;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(value));
    return value;
}

inline std::uint32_t readActlr()
{
    std::uint32_t value;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(value));
    return value;
}

void publishOcmTelemetry(std::uint32_t state)
{
    ocm_status->magic = FREESCOPE_AMP_MAGIC;
    ocm_status->version = FREESCOPE_AMP_VERSION;
    ocm_status->state = state;
    ocm_status->cpu0_ready = ipc->cpu0_ready;
    ocm_status->cpu1_ready = ipc->cpu1_ready;
    ocm_status->teardown_req = ipc->teardown_req;
    ocm_status->cpu1_parked = ipc->cpu1_parked;
    ocm_status->cpu0_parked = ipc->cpu0_parked;
    ocm_status->ui_frames_rendered = ipc->ui_frames_rendered;
    ocm_status->ui_last_frame_us = ipc->ui_last_frame_us;
    ocm_status->ui_mean_frame_us = ipc->ui_mean_frame_us;
    ocm_status->ui_p95_frame_us = ipc->ui_p95_frame_us;
    ocm_status->ui_fps_milli = ipc->ui_fps_milli;
    ocm_status->model_revision = ipc->model_revision;
    ocm_status->waveform_revision = ipc->waveform_revision;
    ocm_status->steady_heap_allocs = ipc->steady_heap_allocs;
    ocm_status->adc_mode = ipc->adc_mode;
    ocm_status->rle_encoded_bytes = ipc->rle_encoded_bytes;
    ocm_status->framebuffer_crc32 = ipc->framebuffer_crc32;
    __asm__ volatile("dsb sy" ::: "memory");
}

std::uint64_t last_ui_revision = ~std::uint64_t{0};

void refreshFrame()
{
    const std::uint64_t rev = model.revision();
    const bool ui_changed = (rev != last_ui_revision);
    view->refresh();
    if (ui_changed) {
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(nullptr);
        last_ui_revision = rev;
    } else {
        runLvglTimers();
    }
    (void)renderer.render(model, *view, framebuffer, background, ui_changed);
}

bool applyCommand(const char* command, char* response, std::size_t capacity)
{
    unsigned channel = 0u;
    double value = 0.0;
    char word[24]{};
    int consumed = 0;
    if (std::sscanf(command, "CH%u:SCALE %lf%n", &channel, &value, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u) {
        static constexpr double kScales[] = {0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0};
        const double target = value / 1000.0;
        for (double s : kScales) {
            if (std::fabs(s - target) <= s * 1e-4) return model.setChannelVoltsPerDivision(channel - 1u, s);
        }
        return model.setChannelVoltsPerDivision(channel - 1u, target);
    }
    if (std::sscanf(command, "CH%u:OFFSET %lf%n", &channel, &value, &consumed) == 2 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u && std::isfinite(value)) {
        const double scale = model.channels()[channel - 1u].voltsPerDivision;
        model.setChannelOffsetDivisions(channel - 1u, value / 1000.0 / scale);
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
    if (std::sscanf(command, "TIM:SCALE %lf%n", &value, &consumed) == 1 && command[consumed] == '\0') {
        static constexpr double kTimebases[] = {
            20e-9, 50e-9, 100e-9, 200e-9, 500e-9, 1e-6,
            2e-6, 5e-6, 10e-6, 20e-6, 50e-6, 100e-6,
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
        if (!model.isRunning()) model.dispatch(UiAction::RunStop);
        return true;
    }
    if (std::strcmp(command, "ACQ:MODE STOP") == 0) {
        if (model.isRunning()) model.dispatch(UiAction::RunStop);
        return true;
    }
    if (std::strcmp(command, "ACQ:MODE SINGLE") == 0) {
        model.dispatch(UiAction::Single);
        return true;
    }
    if (std::strcmp(command, "ACQ:AUTO") == 0) {
        model.dispatch(UiAction::AutoSetup);
        return true;
    }
    if (std::strcmp(command, "UI:MENU OPEN") == 0 || std::strcmp(command, "UI:MENU TOGGLE") == 0) {
        if (!model.menuOpen()) model.dispatch(UiAction::ToggleMenu);
        return true;
    }
    if (std::strcmp(command, "UI:MENU CLOSE") == 0) {
        if (model.menuOpen()) model.dispatch(UiAction::CloseMenu);
        return true;
    }
    if (std::strcmp(command, "UI:CURSOR ON") == 0 || std::strcmp(command, "UI:CURSOR OFF") == 0) {
        const bool requested = std::strcmp(command, "UI:CURSOR ON") == 0;
        if (model.cursorsEnabled() != requested)
            model.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::AddCursor));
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
        if (model.resultTable().visible != requested)
            model.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::Measure));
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
        command[consumed] == '\0' && channel < 10u) {
        model.dispatch(UiAction::SelectPage, static_cast<int>(channel));
        return true;
    }
    if (std::sscanf(command, "UI:SELECT %u%n", &channel, &consumed) == 1 &&
        command[consumed] == '\0' && channel >= 1u && channel <= 4u) {
        model.dispatch(UiAction::SelectChannel, static_cast<int>(channel - 1u));
        return true;
    }
    std::snprintf(response, capacity, "ERR unsupported command\n");
    return false;
}

void publishWave(std::uint32_t timestampUs)
{
    FreescopeAmpWaveSlot wave{};
    const auto& capture = captureSlot(capture_index);
    wave.seq = ipc->wave_seq + 1u;
    wave.timestamp_us = timestampUs;
    wave.model_revision = static_cast<std::uint32_t>(model.revision());
    wave.waveform_revision = static_cast<std::uint32_t>(model.waveformRevision());
    wave.sample_rate_hz = 250000000u;
    wave.timebase_ns_div = static_cast<std::uint32_t>(model.secondsPerDivision() * 1.0e9);
    wave.trig_level_uv = static_cast<std::int32_t>(model.triggerLevelVolts() * 1.0e6);
    wave.acq_mode = model.isRunning() ? 1u : 0u;
    wave.trig_source = static_cast<std::uint8_t>(model.triggerSource());
    wave.trig_edge = model.triggerRisingEdge() ? 0u : 1u;
    wave.selected_channel = static_cast<std::uint8_t>(model.selectedChannelIndex());
    wave.menu_open = model.menuOpen() ? 1u : 0u;
    wave.cursor_enabled = model.cursorsEnabled() ? 1u : 0u;
    wave.zoom_active = model.zoomState().active ? 1u : 0u;
    wave.meas_enabled = model.resultTable().visible ? 1u : 0u;
    wave.point_count = FREESCOPE_AMP_POINTS;
    std::uint8_t enabled_count = 0u;
    for (std::size_t ch = 0u; ch < 4u; ++ch) {
        const auto& state = model.channels()[ch];
        if (state.enabled) {
            wave.channel_mask |= static_cast<std::uint8_t>(1u << ch);
            ++enabled_count;
        }
        wave.volts_per_div_uv[ch] = static_cast<std::uint32_t>(state.voltsPerDivision * 1.0e6);
        wave.offset_uv[ch] = static_cast<std::int32_t>(state.offsetVolts * 1.0e6);
        wave.offset_div_milli[ch] = static_cast<std::int32_t>(state.offsetDivisions * 1000.0);
        wave.ch_coupling[ch] = static_cast<std::uint8_t>((state.acCoupled ? 1u : 0u) |
            (state.terminatedAtFiftyOhms ? 2u : 0u) | (state.bandwidthLimit ? 4u : 0u));
        const auto& source = capture.view.channels[ch];
        wave.meas_freq_hz[ch] = static_cast<std::int32_t>(source.measurements.frequencyHz);
        wave.meas_vpp_uv[ch] = static_cast<std::int32_t>(source.measurements.peakToPeakVolts * 1.0e6);
        wave.meas_rms_uv[ch] = static_cast<std::int32_t>(source.measurements.rmsVolts * 1.0e6);
        wave.meas_mean_uv[ch] = static_cast<std::int32_t>(source.measurements.meanVolts * 1.0e6);
        if (source.samples == nullptr || source.sampleCount == 0u) continue;
        /* Match rgb565_waveform.cpp vertical scaling (10 divisions = +/-5 div -> +/-125 int8). */
        const float sign = state.invert ? -1.0f : 1.0f;
        const float codes_per_div = 25.0f;
        const float sample_gain = static_cast<float>((source.voltsPerCode / 256.0) / state.voltsPerDivision) * sign * codes_per_div;
        const float sample_bias = static_cast<float>(((source.offsetVolts + state.offsetVolts) / state.voltsPerDivision) * sign + state.offsetDivisions) * codes_per_div;
        for (std::size_t point = 0u; point < FREESCOPE_AMP_POINTS; ++point) {
            const std::size_t at = point * source.sampleCount / FREESCOPE_AMP_POINTS;
            const int sample = static_cast<int>(std::lround(static_cast<float>(source.samples[at]) * sample_gain + sample_bias));
            wave.samples[ch][point] = static_cast<std::int8_t>(std::clamp(sample, -128, 127));
        }
    }
    const auto& diagrams = model.diagramSets();
    const std::size_t active = model.activeDiagramSet();
    if (active < diagrams.size()) {
        wave.active_pane_count = static_cast<std::uint8_t>(std::min<std::size_t>(4u, diagrams[active].masks.size()));
        for (std::size_t pane = 0u; pane < wave.active_pane_count; ++pane)
            wave.pane_masks[pane] = diagrams[active].masks[pane];
    }
    wave.arrangement = (wave.active_pane_count == 1u && enabled_count > 1u) ? 1u : 0u;
    wave.cursor_x_milli[0] = static_cast<std::uint16_t>(model.cursorOneFraction() * 1000.0);
    wave.cursor_x_milli[1] = static_cast<std::uint16_t>(model.cursorTwoFraction() * 1000.0);
    std::snprintf(wave.state_json, sizeof(wave.state_json),
        "{\"tb_ns\":%lu,\"acq\":\"%s\",\"trig_src\":%u,\"trig_edge\":\"%s\",\"trig_mv\":%ld,\"model_revision\":%lu,"
        "\"pane_count\":%u,\"panes\":[%lu,%lu,%lu,%lu],\"cursor\":%u,\"menu\":%u,\"zoom\":%u,\"meas_on\":%u,\"sel\":%u,"
        "\"arr\":\"%s\",\"curx\":[%u,%u],\"ch\":["
        "{\"on\":%s,\"mv\":%lu,\"off\":%ld},{\"on\":%s,\"mv\":%lu,\"off\":%ld},{\"on\":%s,\"mv\":%lu,\"off\":%ld},{\"on\":%s,\"mv\":%lu,\"off\":%ld}],\"meas\":["
        "[%ld,%ld,%ld,%ld],[%ld,%ld,%ld,%ld],[%ld,%ld,%ld,%ld],[%ld,%ld,%ld,%ld]]}",
        static_cast<unsigned long>(wave.timebase_ns_div), model.isRunning() ? "RUN" : "STOP",
        static_cast<unsigned>(wave.trig_source + 1u), wave.trig_edge == 0u ? "RISE" : "FALL",
        static_cast<long>(wave.trig_level_uv / 1000), static_cast<unsigned long>(wave.model_revision),
        static_cast<unsigned>(wave.active_pane_count), static_cast<unsigned long>(wave.pane_masks[0]),
        static_cast<unsigned long>(wave.pane_masks[1]), static_cast<unsigned long>(wave.pane_masks[2]),
        static_cast<unsigned long>(wave.pane_masks[3]),
        static_cast<unsigned>(wave.cursor_enabled), static_cast<unsigned>(wave.menu_open),
        static_cast<unsigned>(wave.zoom_active), static_cast<unsigned>(wave.meas_enabled),
        static_cast<unsigned>(wave.selected_channel),
        wave.arrangement != 0u ? "OVERLAY" : "AUTO",
        static_cast<unsigned>(wave.cursor_x_milli[0]), static_cast<unsigned>(wave.cursor_x_milli[1]),
        model.channels()[0].enabled ? "true" : "false", static_cast<unsigned long>(wave.volts_per_div_uv[0] / 1000u), static_cast<long>(wave.offset_uv[0] / 1000),
        model.channels()[1].enabled ? "true" : "false", static_cast<unsigned long>(wave.volts_per_div_uv[1] / 1000u), static_cast<long>(wave.offset_uv[1] / 1000),
        model.channels()[2].enabled ? "true" : "false", static_cast<unsigned long>(wave.volts_per_div_uv[2] / 1000u), static_cast<long>(wave.offset_uv[2] / 1000),
        model.channels()[3].enabled ? "true" : "false", static_cast<unsigned long>(wave.volts_per_div_uv[3] / 1000u), static_cast<long>(wave.offset_uv[3] / 1000),
        static_cast<long>(wave.meas_freq_hz[0]), static_cast<long>(wave.meas_vpp_uv[0]), static_cast<long>(wave.meas_rms_uv[0]), static_cast<long>(wave.meas_mean_uv[0]),
        static_cast<long>(wave.meas_freq_hz[1]), static_cast<long>(wave.meas_vpp_uv[1]), static_cast<long>(wave.meas_rms_uv[1]), static_cast<long>(wave.meas_mean_uv[1]),
        static_cast<long>(wave.meas_freq_hz[2]), static_cast<long>(wave.meas_vpp_uv[2]), static_cast<long>(wave.meas_rms_uv[2]), static_cast<long>(wave.meas_mean_uv[2]),
        static_cast<long>(wave.meas_freq_hz[3]), static_cast<long>(wave.meas_vpp_uv[3]), static_cast<long>(wave.meas_rms_uv[3]), static_cast<long>(wave.meas_mean_uv[3]));
    (void)freescope_amp_publish_wave(ipc, &wave);
    ipc->model_revision = wave.model_revision;
    ipc->waveform_revision = wave.waveform_revision;
}

void encodeFramebuffer()
{
    auto* output = reinterpret_cast<volatile std::uint32_t*>(kRleAddress);
    const std::size_t maxWords = kRleCapacityBytes / sizeof(std::uint32_t);
    static std::uint32_t crcTable[256];
    static bool crcInit = false;
    if (!crcInit) {
        for (std::uint32_t i = 0u; i < 256u; ++i) {
            std::uint32_t c = i;
            for (unsigned b = 0u; b < 8u; ++b)
                c = (c & 1u) ? (0xedb88320u ^ (c >> 1u)) : (c >> 1u);
            crcTable[i] = c;
        }
        crcInit = true;
    }
    const auto* rawBytes = reinterpret_cast<const std::uint8_t*>(framebuffer);
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0u; i < kPixels * sizeof(std::uint16_t); ++i)
        crc = crcTable[(crc ^ rawBytes[i]) & 0xffu] ^ (crc >> 8u);
    crc ^= 0xffffffffu;

    std::size_t count = 0u;
    for (std::size_t pixel = 0u; pixel < kPixels;) {
        const std::uint16_t color = framebuffer[pixel];
        std::uint32_t run = 1u;
        while (pixel + run < kPixels && run < 65535u && framebuffer[pixel + run] == color) ++run;
        if (count + 4u >= maxWords) { count = 0u; break; }
        output[4u + count++] = run | (static_cast<std::uint32_t>(color) << 16u);
        pixel += run;
    }
    output[0] = 0x3443524Cu;
    output[1] = static_cast<std::uint32_t>(kPixels * sizeof(std::uint16_t));
    output[2] = static_cast<std::uint32_t>(count * sizeof(std::uint32_t));
    output[3] = crc;
    ipc->framebuffer_crc32 = crc;
    ipc->rle_encoded_bytes = count == 0u ? 0u : static_cast<std::uint32_t>(16u + count * sizeof(std::uint32_t));
    if (count != 0u) freescope_cache_clean_range(reinterpret_cast<const void*>(kRleAddress),
                                                  16u + count * sizeof(std::uint32_t));
}

void scopeUiTask(void*)
{
    ipc->cpu0_ready = FREESCOPE_AMP_CPU0_READY;
    ocm_status->active_sctlr = readSctlr();
    ocm_status->active_actlr = readActlr();
    ocm_status->active_scu_ctrl = readRegister(0xF8F00000u);
    ocm_status->active_l2_ctrl = readRegister(0xF8F02100u);
    publishOcmTelemetry(1u);
    __asm__ volatile("dsb sy" ::: "memory");
    std::uint32_t clock_frames = 0u;
    for (;;) {
        FreescopeAmpCommand command{};
        while (freescope_amp_command_pop(ipc, &command)) {
            char response[128] = "ERR invalid command\n";
            if (applyCommand(command.cmd, response, sizeof(response)))
                std::snprintf(response, sizeof(response), "OK\n");
            if (std::strncmp(response, "ERR", 3u) != 0) std::snprintf(response, sizeof(response), "OK\n");
            /* Publish updated ScopeModel state before acknowledging so CPU1 never serves stale JSON. */
            publishWave(static_cast<std::uint32_t>(freescope_timer_cycles() * 1000000u / freescope_timer_hz()));
            freescope_amp_set_response(ipc, command.seq, response);
        }
        const std::uint64_t start = freescope_timer_cycles();
        if (model.isRunning()) {
            ++capture_index;
            (void)model.ingestExternalCapture(captureSlot(capture_index).view);
            if (model.captureMode() == CaptureMode::Single) model.dispatch(UiAction::RunStop);
        }
        advanceTicks(1u);
        beginAllocationTracking();
        refreshFrame();
        endAllocationTracking();
        const std::uint64_t mid = freescope_timer_cycles();
        publishWave(static_cast<std::uint32_t>(mid * 1000000u / freescope_timer_hz()));
        const std::uint64_t end = freescope_timer_cycles();
        const std::uint32_t elapsed = static_cast<std::uint32_t>((end - start) * 1000000u / freescope_timer_hz());
        frame_durations[frame_duration_count++ % 128u] = elapsed;
        ipc->ui_last_frame_us = elapsed;
        ++ipc->ui_frames_rendered;
        ipc->ui_mean_frame_us = ipc->ui_frames_rendered == 1u ? elapsed : (ipc->ui_mean_frame_us * 7u + elapsed) / 8u;
        ipc->ui_fps_milli = ipc->ui_mean_frame_us == 0u ? 1000000u : 1000000000u / ipc->ui_mean_frame_us;
        ipc->steady_heap_allocs += allocationCount();
        ipc->adc_mode = 4u;
        last_model_revision = static_cast<std::uint32_t>(model.revision());
        last_waveform_revision = static_cast<std::uint32_t>(model.waveformRevision());
        if (++clock_frames >= 100u) {
            model.advanceFixedClockSeconds(1u);
            clock_frames = 0u;
        }
        if ((ipc->ui_frames_rendered & 15u) == 0u) {
            const std::size_t count = std::min<std::size_t>(frame_duration_count, 128u);
            std::uint32_t ordered[128];
            for (std::size_t i = 0u; i < count; ++i) ordered[i] = frame_durations[i];
            std::sort(ordered, ordered + count);
            if (count != 0u) ipc->ui_p95_frame_us = ordered[((count - 1u) * 95u) / 100u];
        }
        if (ipc->ui_frames_rendered % 10u == 0u) publishOcmTelemetry(1u);
        if (ipc->teardown_req != 0u) break;
    }

    const std::uint64_t deadline = freescope_timer_cycles() +
        (static_cast<std::uint64_t>(freescope_timer_hz()) * 3u);
    while (ipc->cpu1_parked == 0u && freescope_timer_cycles() < deadline) { }
    refreshFrame();
    encodeFramebuffer();
    ocm_status->teardown_req = ipc->teardown_req;
    ocm_status->cpu1_parked = ipc->cpu1_parked;
    writeRegister(kTimerControl, 0u);
    writeRegister(kGicCControl, 0u);
    __asm__ volatile("dsb sy\n\tcpsid if\n\tisb" ::: "memory");
    if (ipc->cpu1_parked == 0u) {
        /* Refuse to disable shared GICD/PL310/SCU while CPU1 has not confirmed parked. */
        ocm_status->error_code = 1u;
        ocm_status->teardown_gicd_ctlr = readRegister(kGicDControl);
        ocm_status->teardown_gicc_ctlr = readRegister(kGicCControl);
        ocm_status->teardown_timer_ctlr = readRegister(kTimerControl);
        ocm_status->teardown_sctlr = readSctlr();
        ocm_status->teardown_actlr = readActlr();
        ocm_status->teardown_scu_ctrl = readRegister(0xF8F00000u);
        ocm_status->teardown_l2_ctrl = readRegister(0xF8F02100u);
        publishOcmTelemetry(4u);
        __asm__ volatile("dsb sy" ::: "memory");
        amp_cpu0_teardown_park();
    }
    writeRegister(kGicDControl, 0u);
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
    ocm_status->teardown_gicd_ctlr = readRegister(kGicDControl);
    ocm_status->teardown_gicc_ctlr = readRegister(kGicCControl);
    ocm_status->teardown_timer_ctlr = readRegister(kTimerControl);
    freescope_cache_disable();
    ipc->cpu0_parked = 1u;
    ocm_status->cpu0_parked = 1u;
    ocm_status->teardown_sctlr = readSctlr();
    ocm_status->teardown_actlr = readActlr();
    ocm_status->teardown_scu_ctrl = readRegister(0xF8F00000u);
    ocm_status->teardown_l2_ctrl = readRegister(0xF8F02100u);
    publishOcmTelemetry(3u);
    __asm__ volatile("dsb sy" ::: "memory");
    amp_cpu0_teardown_park();
}

} // namespace

extern "C" void FreeRTOS_Tick_Handler(void);
extern "C" void vPortInstallFreeRTOSVectorTable(void);
extern "C" void amp_cpu0_teardown_park(void);
extern "C" volatile std::uint32_t UndefinedExceptionAddr;
extern "C" volatile std::uint32_t DataAbortAddr;
extern "C" volatile std::uint32_t PrefetchAbortAddr;
volatile std::uint32_t UndefinedExceptionAddr;
volatile std::uint32_t DataAbortAddr;
volatile std::uint32_t PrefetchAbortAddr;
extern "C" void FIQInterrupt(void) { for (;;) __asm__ volatile("wfi"); }
extern "C" void UndefinedException(void) { for (;;) __asm__ volatile("wfi"); }
extern "C" void DataAbortInterrupt(void) { for (;;) __asm__ volatile("wfi"); }
extern "C" void PrefetchAbortInterrupt(void) { for (;;) __asm__ volatile("wfi"); }
extern "C" void freescope_c4_trace_switched_out(void) { }
extern "C" void freescope_c4_trace_switched_in(void) { }
extern "C" __attribute__((noinline, used)) void amp_cpu0_teardown_park(void)
{
    __asm__ volatile("cps #0x13\n\tisb" ::: "memory");
    for (;;) __asm__ volatile("wfi");
}
extern "C" void freescope_c4_clear_tick_interrupt(void) { writeRegister(0xF8F0060Cu, 1u); }
extern "C" void freescope_c4_setup_tick_interrupt(void)
{
    writeRegister(kGicCControl, 0u);
    writeRegister(kGicDControl, 0u);
    writeRegister(0xF8F01180u, 0xffffffffu);
    *reinterpret_cast<volatile std::uint8_t*>(0xF8F0141Du) = 0xF0u;
    writeRegister(kGicCControl + 8u, 2u);
    writeRegister(kGicCControl + 4u, 0xffu);
    writeRegister(0xF8F00608u, 0u);
    writeRegister(0xF8F0060Cu, 1u);
    writeRegister(0xF8F00600u, FREESCOPE_GLOBAL_TIMER_HZ / configTICK_RATE_HZ - 1u);
    writeRegister(0xF8F01100u, 1u << 29u);
    writeRegister(kGicCControl, 1u);
    writeRegister(kGicDControl, 1u);
    writeRegister(0xF8F00608u, 7u);
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}
extern "C" void vApplicationFPUSafeIRQHandler(std::uint32_t iar)
{
    if ((iar & 0x3ffu) == 29u) FreeRTOS_Tick_Handler();
}
extern "C" void vApplicationGetIdleTaskMemory(StaticTask_t** tcb, StackType_t** stack, std::uint32_t* words)
{
    *tcb = &idle_tcb; *stack = idle_stack; *words = configMINIMAL_STACK_SIZE;
}
extern "C" void vApplicationMallocFailedHook(void) { for (;;) __asm__ volatile("wfi"); }
extern "C" void vApplicationStackOverflowHook(TaskHandle_t, char*) { for (;;) __asm__ volatile("wfi"); }

extern "C" int main(void)
{
    std::memset(reinterpret_cast<void*>(kTelemetryAddress), 0, sizeof(FreescopeAmpStatus));
    ocm_status->magic = FREESCOPE_AMP_MAGIC;
    ocm_status->version = FREESCOPE_AMP_VERSION;
    freescope_cache_enable();
    freescope_timer_init();
    std::memset(framebuffer, 0, kPixels * sizeof(std::uint16_t));
    std::memset(background, 0, kPixels * sizeof(std::uint16_t));
    if (!initializeCapturePipeline(dsp::AdcMode::Quad) || !prepareCaptureSlots())
        for (;;) __asm__ volatile("wfi");

    ui::scale.factor = 1.0;
    initializeDisplay(framebuffer, false);
    ui::initFonts();
    lv_group_t* group = lv_group_create();
    if (group == nullptr) for (;;) __asm__ volatile("wfi");
    lv_group_set_default(group);
    model.dispatch(UiAction::ToggleChannel, 3);
    for (std::size_t ch = 0u; ch < 4u; ++ch) (void)model.setChannelVoltsPerDivision(ch, 0.2);
    (void)model.setTimebaseSecondsPerDivision(1.0e-6);
    model.setFixedClock(2026, 12, 1, 12, 0, 0);
    (void)model.ingestExternalCapture(captureSlot(0u).view);
    view = new ScopeView(model, group);
    view->setDirectWaveformMode(true);
    view->build();
    renderer.reset();
    refreshFrame();
    std::memset(reinterpret_cast<void*>(0x0F000000u), 0, sizeof(FreescopeAmpIpc));
    ipc->magic = FREESCOPE_AMP_MAGIC;
    ipc->version = FREESCOPE_AMP_VERSION;
    publishWave(0u);
    if (xTaskCreate(scopeUiTask, "ScopeUI", 32768u, nullptr, tskIDLE_PRIORITY + 2u, nullptr) != pdPASS)
        for (;;) __asm__ volatile("wfi");
    vPortInstallFreeRTOSVectorTable();
    vTaskStartScheduler();
    return 1;
}
