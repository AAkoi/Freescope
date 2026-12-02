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
#include <arm_neon.h>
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
bool single_shot_armed = false;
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

/* ARMv7 NEON 16-sample/iteration rising-edge trigger search with hysteresis. */
int neonFindRisingTrigger(const std::int8_t* data, std::size_t n, std::int8_t lowThr, std::int8_t highThr)
{
    const int8x16_t vLow = vdupq_n_s8(lowThr);
    const int8x16_t vHigh = vdupq_n_s8(highThr);
    bool armed = false;
    std::size_t i = 0u;
    for (; i + 16u <= n; i += 16u) {
        const int8x16_t v = vld1q_s8(data + i);
        if (!armed) {
            const uint8x16_t lt = vcltq_s8(v, vLow);
            const uint64x2_t p = vreinterpretq_u64_u8(lt);
            if ((vgetq_lane_u64(p, 0) | vgetq_lane_u64(p, 1)) != 0ULL) {
                for (std::size_t k = 0u; k < 16u; ++k) {
                    if (!armed && data[i + k] < lowThr) armed = true;
                    else if (armed && data[i + k] >= highThr) return static_cast<int>(i + k);
                }
            }
        } else {
            const uint8x16_t ge = vcgeq_s8(v, vHigh);
            const uint64x2_t p = vreinterpretq_u64_u8(ge);
            if ((vgetq_lane_u64(p, 0) | vgetq_lane_u64(p, 1)) != 0ULL) {
                for (std::size_t k = 0u; k < 16u; ++k) {
                    if (data[i + k] >= highThr) return static_cast<int>(i + k);
                }
            }
        }
    }
    for (; i < n; ++i) {
        if (!armed && data[i] < lowThr) armed = true;
        else if (armed && data[i] >= highThr) return static_cast<int>(i);
    }
    return -1;
}

/* Real-hardware multi-wave accumulation (wfms/s) benchmark at 60 Hz display refresh.
 * Uses L1-resident column-major bit-planes (1024x256 = 32 KiB, 1 cache line/col)
 * + ARMv7 NEON 16-byte SIMD trigger + dirty-bit composite to 2160x1080 RGB565 DDR. */
void runWavesBench(char* response, std::size_t capacity)
{
    static std::int8_t adc_buf[4][2048] __attribute__((aligned(32)));
    static std::uint32_t cur_plane[4][1024][8] __attribute__((aligned(32)));
    static std::uint32_t prev_plane[4][1024][8] __attribute__((aligned(32)));
    const auto& cap = captureSlot(capture_index);
    for (std::size_t ch = 0u; ch < 4u; ++ch) {
        const auto& src = cap.view.channels[ch];
        for (std::size_t i = 0u; i < 2048u; ++i) {
            const std::size_t idx = i < src.sampleCount ? i : (i % src.sampleCount);
            adc_buf[ch][i] = static_cast<std::int8_t>(std::clamp<int>(src.samples[idx] >> 8, -128, 127));
        }
    }

    const std::uint64_t hz = freescope_timer_hz();
    /* 1) NEON trigger latency over 1024 samples (256 iterations) */
    volatile int trig_sink = 0;
    const std::uint64_t t0 = freescope_timer_cycles();
    for (int it = 0; it < 256; ++it) {
        trig_sink += neonFindRisingTrigger(adc_buf[0] + (it & 15), 1024u, -2, 2);
    }
    const std::uint64_t t1 = freescope_timer_cycles();
    const std::uint32_t trig_ns = static_cast<std::uint32_t>((t1 - t0) * 1000000000ULL / (hz * 256ULL));

    auto plotColumnBitSpan = [](std::uint32_t col[8], int lo, int hi) __attribute__((always_inline)) {
        const unsigned uLo = static_cast<unsigned>(lo);
        const unsigned uHi = static_cast<unsigned>(hi);
        const unsigned w0 = uLo >> 5u;
        const unsigned w1 = uHi >> 5u;
        const unsigned b0 = uLo & 31u;
        const unsigned b1 = uHi & 31u;
        if (w0 == w1) {
            col[w0] |= (~0u << b0) & (~0u >> (31u - b1));
        } else {
            col[w0] |= (~0u << b0);
            for (unsigned w = w0 + 1u; w < w1; ++w) col[w] = 0xFFFFFFFFu;
            col[w1] |= (~0u >> (31u - b1));
        }
    };

    auto benchAccum = [&](std::size_t numCh, std::size_t pts, int wavesPerFrame,
                          std::uint32_t& outPerWaveNs, std::uint32_t& outWfms60Hz,
                          std::uint32_t& outOhUs) {
        constexpr int paneY0 = 120;
        const std::uint16_t cols[4] = {0xFFE0u, 0x3786u, 0xFB40u, 0x8CBFu};
        const std::size_t xStep = pts <= 256u ? 4u : 1u;
        for (std::size_t ch = 0u; ch < numCh; ++ch) {
            std::memset(cur_plane[ch], 0, pts * 32u);
            std::memset(prev_plane[ch], 0, pts * 32u);
        }

        /* A) Measure K triggered waves: NEON trigger + L1 column-major bit-plane accumulation */
        const std::uint64_t w0 = freescope_timer_cycles();
        for (int w = 0; w < wavesPerFrame; ++w) {
            const int off = neonFindRisingTrigger(adc_buf[0] + (w & 63), pts, -2, 2);
            const std::size_t baseIdx = off > 0 ? static_cast<std::size_t>(off) : 0u;
            for (std::size_t ch = 0u; ch < numCh; ++ch) {
                const std::int8_t* __restrict__ s = adc_buf[ch] + (baseIdx & 255u);
                std::uint32_t (*__restrict__ pl)[8] = cur_plane[ch];
                int prevY = 128 - static_cast<int>(s[0]);
                if (prevY < 0) prevY = 0;
                else if (prevY > 255) prevY = 255;
                for (std::size_t p = 0u; p < pts; ++p) {
                    int y = 128 - static_cast<int>(s[p]);
                    if (y < 0) y = 0;
                    else if (y > 255) y = 255;
                    const int lo = y < prevY ? y : prevY;
                    const int hi = y > prevY ? y : prevY;
                    plotColumnBitSpan(pl[p], lo, hi);
                    prevY = y;
                }
            }
        }
        const std::uint64_t w1 = freescope_timer_cycles();
        const std::uint64_t wave_total_ns = (w1 - w0) * 1000000000ULL / hz;
        outPerWaveNs = static_cast<std::uint32_t>(wave_total_ns / static_cast<std::uint64_t>(wavesPerFrame));

        /* B) Measure 1 display frame (60 Hz) overhead: composite set bits -> DDR + cache clean + clear plane */
        const std::uint64_t oh0 = freescope_timer_cycles();
        for (std::size_t ch = 0u; ch < numCh; ++ch) {
            const int px0 = (ch & 1u) ? (74 + 1024) : 74;
            const int py0 = paneY0 + ((ch >> 1u) ? 420 : 0);
            const std::uint16_t color = cols[ch];
            for (std::size_t p = 0u; p < pts; ++p) {
                const int x = px0 + static_cast<int>(p * xStep);
                for (unsigned word = 0u; word < 8u; ++word) {
                    std::uint32_t erase = prev_plane[ch][p][word] & ~cur_plane[ch][p][word];
                    while (erase != 0u) {
                        const unsigned bit = static_cast<unsigned>(__builtin_ctz(erase));
                        erase &= (erase - 1u);
                        const std::size_t idx = static_cast<std::size_t>(py0 + static_cast<int>(word * 32u + bit)) * kWidth + static_cast<std::size_t>(x);
                        framebuffer[idx] = background[idx];
                    }
                    std::uint32_t draw = cur_plane[ch][p][word];
                    while (draw != 0u) {
                        const unsigned bit = static_cast<unsigned>(__builtin_ctz(draw));
                        draw &= (draw - 1u);
                        const std::size_t idx = static_cast<std::size_t>(py0 + static_cast<int>(word * 32u + bit)) * kWidth + static_cast<std::size_t>(x);
                        framebuffer[idx] = color;
                    }
                    prev_plane[ch][p][word] = cur_plane[ch][p][word];
                    cur_plane[ch][p][word] = 0u;
                }
            }
            /* Clean the affected pane strip in one contiguous range per pane (256 rows x 1024 px). */
            FreescopeCacheRange ranges[256];
            for (int r = 0; r < 256; ++r) {
                ranges[r] = {framebuffer + static_cast<std::size_t>(py0 + r) * kWidth + static_cast<std::size_t>(px0),
                             1024u * sizeof(std::uint16_t)};
            }
            freescope_cache_clean_ranges(ranges, 256u);
        }
        const std::uint64_t oh1 = freescope_timer_cycles();
        const std::uint64_t overhead_us = (oh1 - oh0) * 1000000ULL / hz;
        outOhUs = static_cast<std::uint32_t>(overhead_us);

        /* Sustainable 60 Hz display wfms/s: remaining budget per 16.667 ms frame / per-wave ns * 60 */
        const std::uint64_t budget_us = overhead_us < 16667ULL ? (16667ULL - overhead_us) : 0ULL;
        const std::uint64_t waves_per_60hz_frame = outPerWaveNs > 0u ? (budget_us * 1000ULL / outPerWaveNs) : 0ULL;
        outWfms60Hz = static_cast<std::uint32_t>(waves_per_60hz_frame * 60ULL);
    };

    std::uint32_t ns1_256 = 0u, wfms1_256 = 0u, oh1_256 = 0u;
    std::uint32_t ns1_1024 = 0u, wfms1_1024 = 0u, oh1_1024 = 0u;
    std::uint32_t ns4_1024 = 0u, wfms4_1024 = 0u, oh4_1024 = 0u;
    benchAccum(1u, 256u, 512, ns1_256, wfms1_256, oh1_256);
    benchAccum(1u, 1024u, 256, ns1_1024, wfms1_1024, oh1_1024);
    benchAccum(4u, 1024u, 64, ns4_1024, wfms4_1024, oh4_1024);

    /* Restore clean UI framebuffer */
    last_ui_revision = ~std::uint64_t{0};
    refreshFrame();
    std::snprintf(response, capacity,
        "OK trig_ns=%lu w1_256=%lu (%lu ns oh=%luus) w1_1024=%lu (%lu ns oh=%luus) w4_1024=%lu (%lu ns oh=%luus) s=%d\n",
        static_cast<unsigned long>(trig_ns),
        static_cast<unsigned long>(wfms1_256), static_cast<unsigned long>(ns1_256), static_cast<unsigned long>(oh1_256),
        static_cast<unsigned long>(wfms1_1024), static_cast<unsigned long>(ns1_1024), static_cast<unsigned long>(oh1_1024),
        static_cast<unsigned long>(wfms4_1024), static_cast<unsigned long>(ns4_1024), static_cast<unsigned long>(oh4_1024),
        static_cast<int>(trig_sink & 1));
}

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

bool applyCommand(const char* command, char* response, std::size_t capacity)
{
    unsigned channel = 0u;
    double value = 0.0;
    char word[24]{};
    int consumed = 0;
    if (std::strcmp(command, "WAVES:BENCH") == 0) {
        runWavesBench(response, capacity);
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
        model.dispatch(UiAction::Single);
        return true;
    }
    if (std::strcmp(command, "ACQ:AUTO") == 0) {
        single_shot_armed = false;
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
    const double first_time = model.screenTime(0.0);
    const double time_span = model.screenTime(1.0) - first_time;
    static constexpr double kProbeMults[4] = {1.0, 10.0, 100.0, 1000.0};
    static constexpr unsigned kProbeInts[4] = {1u, 10u, 100u, 1000u};
    std::uint8_t enabled_count = 0u;
    for (std::size_t ch = 0u; ch < 4u; ++ch) {
        const auto& state = model.channels()[ch];
        const double probe = kProbeMults[std::clamp(state.probeRatioIndex, 0, 3)];
        const double sign = state.invert ? -1.0 : 1.0;
        if (state.enabled) {
            wave.channel_mask |= static_cast<std::uint8_t>(1u << ch);
            ++enabled_count;
        }
        wave.volts_per_div_uv[ch] = static_cast<std::uint32_t>(state.voltsPerDivision * probe * 1.0e6);
        const double total_off_v = (state.offsetVolts + state.offsetDivisions * state.voltsPerDivision) * probe;
        wave.offset_uv[ch] = static_cast<std::int32_t>(std::lround(total_off_v * 1.0e6));
        wave.offset_div_milli[ch] = static_cast<std::int32_t>(state.offsetDivisions * 1000.0);
        wave.ch_coupling[ch] = static_cast<std::uint8_t>(
            (state.coupling == Coupling::AC ? 1u : (state.coupling == Coupling::GND ? 8u : 0u)) |
            (state.terminatedAtFiftyOhms ? 2u : 0u) | (state.bandwidthLimit ? 4u : 0u));
        const auto& source = capture.view.channels[ch];
        if (state.coupling == Coupling::GND) {
            wave.meas_freq_hz[ch] = 0;
            wave.meas_vpp_uv[ch] = 0;
            wave.meas_rms_uv[ch] = 0;
            wave.meas_mean_uv[ch] = 0;
            const auto gnd_code = static_cast<std::int8_t>(std::clamp<int>(
                static_cast<int>(std::lround(state.offsetDivisions * 25.0)), -128, 127));
            std::memset(wave.samples[ch], static_cast<unsigned char>(gnd_code), FREESCOPE_AMP_POINTS);
            continue;
        }
        const double mean_v = source.measurements.meanVolts * sign * probe;
        const double rms_v = source.measurements.rmsVolts * probe;
        const double ac_rms_v = std::sqrt(std::max(0.0, rms_v * rms_v - mean_v * mean_v));
        wave.meas_freq_hz[ch] = static_cast<std::int32_t>(source.measurements.frequencyHz);
        wave.meas_vpp_uv[ch] = static_cast<std::int32_t>(source.measurements.peakToPeakVolts * probe * 1.0e6);
        wave.meas_rms_uv[ch] = static_cast<std::int32_t>((state.coupling == Coupling::AC ? ac_rms_v : rms_v) * 1.0e6);
        wave.meas_mean_uv[ch] = static_cast<std::int32_t>((state.coupling == Coupling::AC ? 0.0 : mean_v) * 1.0e6);
        if (source.samples == nullptr || source.sampleCount == 0u) continue;
        /* Match rgb565_waveform.cpp exact timebase slicing & vertical scaling (+/-5 div -> +/-125 int8), pure Q16 integer. */
        const double ac_remove = state.coupling == Coupling::AC ? source.measurements.meanVolts : 0.0;
        const double codes_per_div = 25.0;
        const double sample_gain = ((source.voltsPerCode / 256.0) / state.voltsPerDivision * sign) * codes_per_div;
        const double sample_bias = (((source.offsetVolts - ac_remove + state.offsetVolts) / state.voltsPerDivision) * sign + state.offsetDivisions) * codes_per_div;
        const std::int32_t gain_q16 = static_cast<std::int32_t>(std::llround(sample_gain * 65536.0));
        const std::int32_t bias_q16 = static_cast<std::int32_t>(std::llround(sample_bias * 65536.0)) + 32768;
        const double first_pos = (capture.view.triggerTimeSeconds + first_time) * source.sampleRateHz -
                                 static_cast<double>(source.firstSample);
        const double step_pos = (time_span > 0.0 ? time_span : (static_cast<double>(source.sampleCount) / source.sampleRateHz)) *
                                source.sampleRateHz / static_cast<double>(FREESCOPE_AMP_POINTS - 1u);
        std::int64_t pos_q16 = static_cast<std::int64_t>(std::llround(first_pos * 65536.0));
        const std::int64_t step_q16 = static_cast<std::int64_t>(std::llround(step_pos * 65536.0));
        const std::int64_t max_q16 = static_cast<std::int64_t>(source.sampleCount - 1u) << 16;
        const std::int16_t* __restrict__ src_samples = source.samples;
        std::int8_t* __restrict__ dst_samples = wave.samples[ch];
        for (std::size_t point = 0u; point < FREESCOPE_AMP_POINTS; ++point, pos_q16 += step_q16) {
            if (pos_q16 < 0 || pos_q16 > max_q16) {
                dst_samples[point] = 0;
                continue;
            }
            const std::size_t at = static_cast<std::size_t>(pos_q16 >> 16);
            int sample = (static_cast<std::int32_t>(src_samples[at]) * gain_q16 + bias_q16) >> 16;
            if (sample < -128) sample = -128;
            else if (sample > 127) sample = 127;
            dst_samples[point] = static_cast<std::int8_t>(sample);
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
    const char* edgeStr = model.triggerSlope() == TriggerSlope::Falling ? "FALL" :
                          (model.triggerSlope() == TriggerSlope::Both ? "BOTH" : "RISE");
    std::snprintf(wave.state_json, sizeof(wave.state_json),
        "{\"tb_ns\":%lu,\"acq\":\"%s\",\"trig_src\":%u,\"trig_edge\":\"%s\",\"trig_mv\":%ld,\"model_revision\":%lu,"
        "\"pane_count\":%u,\"panes\":[%lu,%lu,%lu,%lu],\"cursor\":%u,\"menu\":%u,\"zoom\":%u,\"meas_on\":%u,\"sel\":%u,"
        "\"arr\":\"%s\",\"curx\":[%u,%u],\"ch\":["
        "{\"on\":%s,\"mv\":%lu,\"off\":%ld,\"c\":%u,\"inv\":%u,\"p\":%u},"
        "{\"on\":%s,\"mv\":%lu,\"off\":%ld,\"c\":%u,\"inv\":%u,\"p\":%u},"
        "{\"on\":%s,\"mv\":%lu,\"off\":%ld,\"c\":%u,\"inv\":%u,\"p\":%u},"
        "{\"on\":%s,\"mv\":%lu,\"off\":%ld,\"c\":%u,\"inv\":%u,\"p\":%u}],\"meas\":["
        "[%ld,%ld,%ld,%ld],[%ld,%ld,%ld,%ld],[%ld,%ld,%ld,%ld],[%ld,%ld,%ld,%ld]]}",
        static_cast<unsigned long>(wave.timebase_ns_div), model.isRunning() ? "RUN" : "STOP",
        static_cast<unsigned>(wave.trig_source + 1u), edgeStr,
        static_cast<long>(wave.trig_level_uv / 1000), static_cast<unsigned long>(wave.model_revision),
        static_cast<unsigned>(wave.active_pane_count), static_cast<unsigned long>(wave.pane_masks[0]),
        static_cast<unsigned long>(wave.pane_masks[1]), static_cast<unsigned long>(wave.pane_masks[2]),
        static_cast<unsigned long>(wave.pane_masks[3]),
        static_cast<unsigned>(wave.cursor_enabled), static_cast<unsigned>(wave.menu_open),
        static_cast<unsigned>(wave.zoom_active), static_cast<unsigned>(wave.meas_enabled),
        static_cast<unsigned>(wave.selected_channel),
        wave.arrangement != 0u ? "OVERLAY" : "AUTO",
        static_cast<unsigned>(wave.cursor_x_milli[0]), static_cast<unsigned>(wave.cursor_x_milli[1]),
        model.channels()[0].enabled ? "true" : "false", static_cast<unsigned long>(wave.volts_per_div_uv[0] / 1000u), static_cast<long>(wave.offset_uv[0] / 1000), static_cast<unsigned>(model.channels()[0].coupling), model.channels()[0].invert ? 1u : 0u, kProbeInts[std::clamp(model.channels()[0].probeRatioIndex, 0, 3)],
        model.channels()[1].enabled ? "true" : "false", static_cast<unsigned long>(wave.volts_per_div_uv[1] / 1000u), static_cast<long>(wave.offset_uv[1] / 1000), static_cast<unsigned>(model.channels()[1].coupling), model.channels()[1].invert ? 1u : 0u, kProbeInts[std::clamp(model.channels()[1].probeRatioIndex, 0, 3)],
        model.channels()[2].enabled ? "true" : "false", static_cast<unsigned long>(wave.volts_per_div_uv[2] / 1000u), static_cast<long>(wave.offset_uv[2] / 1000), static_cast<unsigned>(model.channels()[2].coupling), model.channels()[2].invert ? 1u : 0u, kProbeInts[std::clamp(model.channels()[2].probeRatioIndex, 0, 3)],
        model.channels()[3].enabled ? "true" : "false", static_cast<unsigned long>(wave.volts_per_div_uv[3] / 1000u), static_cast<long>(wave.offset_uv[3] / 1000), static_cast<unsigned>(model.channels()[3].coupling), model.channels()[3].invert ? 1u : 0u, kProbeInts[std::clamp(model.channels()[3].probeRatioIndex, 0, 3)],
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
    std::uint64_t last_publish_cycles = 0u;
    std::uint64_t last_published_rev = ~std::uint64_t{0};
    const std::uint64_t publish_interval_cycles = freescope_timer_hz() / 100u; /* 100 Hz max IPC wave push (>60 Hz WS) */
    for (;;) {
        FreescopeAmpCommand command{};
        while (freescope_amp_command_pop(ipc, &command)) {
            char response[128] = "ERR invalid command\n";
            if (applyCommand(command.cmd, response, sizeof(response))) {
                if (std::strncmp(response, "OK", 2u) != 0) std::snprintf(response, sizeof(response), "OK\n");
            }
            /* Publish updated ScopeModel state before acknowledging so CPU1 never serves stale JSON. */
            const std::uint64_t now_cmd = freescope_timer_cycles();
            publishWave(static_cast<std::uint32_t>(now_cmd * 1000000u / freescope_timer_hz()));
            last_publish_cycles = now_cmd;
            last_published_rev = model.revision();
            freescope_amp_set_response(ipc, command.seq, response);
        }
        const std::uint64_t start = freescope_timer_cycles();
        if (model.isRunning()) {
            ++capture_index;
            (void)model.ingestExternalCapture(captureSlot(capture_index).view);
            if (single_shot_armed) {
                single_shot_armed = false;
                if (model.isRunning()) model.dispatch(UiAction::RunStop);
            }
        }
        advanceTicks(1u);
        beginAllocationTracking();
        refreshFrame();
        endAllocationTracking();
        const std::uint64_t mid = freescope_timer_cycles();
        if (model.revision() != last_published_rev || (mid - last_publish_cycles) >= publish_interval_cycles) {
            publishWave(static_cast<std::uint32_t>(mid * 1000000u / freescope_timer_hz()));
            last_publish_cycles = mid;
            last_published_rev = model.revision();
        }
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
    model.dispatch(UiAction::SelectChannel, 0);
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
