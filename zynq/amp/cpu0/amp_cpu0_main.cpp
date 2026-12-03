#include "amp_ipc.h"
#include "bus_scpi.hpp"
#include "capture_pipeline.hpp"
#include "c4_port.hpp"
#include "core_fft.hpp"
#include "deep_memory.hpp"
#include "display_dsp.hpp"
#include "rgb565_waveform.hpp"
#include "scope_model.hpp"
#include "scope_view.hpp"
#include "stm32_link_bridge.hpp"
#include "ui_json.hpp"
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
freescope::amp::Stm32LinkBridge stm32_link;
ScopeView* view;
Rgb565WaveformRenderer renderer;
std::uint32_t capture_index;
std::uint32_t frame_durations[128];
std::uint32_t frame_duration_count;
std::uint32_t last_model_revision;
std::uint32_t last_waveform_revision;
bool single_shot_armed = false;
std::uint64_t single_armed_rev = 0u;
bool deep_mode_active = false;
bool deep_config_dirty = false;
std::size_t deep_last_depth = 0u;
double deep_last_tb = 0.0;
std::uint64_t deep_last_trig_hash = 0u;
std::uint64_t deep_revision = 1000u;
std::uint32_t deep_tick_counter = 0u;
double g_roll_phase_sec = 0.0;
std::uint32_t g_roll_last_us = 0u;
std::size_t g_roll_sample_offset = 0u;
StaticTask_t idle_tcb;

const ExternalCaptureView& activeCaptureView()
{
    if (deep_mode_active && deepMemoryPool().attached() && deepMemoryPool().activeSampleCount() >= 2u) {
        return deepMemoryPool().captureView();
    }
    return captureSlot(capture_index).view;
}

std::uint64_t computeTriggerConfigHash(const ScopeModel& m)
{
    std::uint64_t h = 1469598103934665603ULL;
    auto mix = [&](std::uint64_t v) { h ^= v; h *= 1099511628211ULL; };
    mix(static_cast<std::uint64_t>(m.triggerType()));
    mix(static_cast<std::uint64_t>(m.triggerSlope()));
    mix(static_cast<std::uint64_t>(m.pulseCondition()));
    mix(static_cast<std::uint64_t>(std::llround(m.pulseWidthSeconds() * 1e12)));
    mix(static_cast<std::uint64_t>(std::llround(m.triggerLevelVolts() * 1e6)));
    mix(static_cast<std::uint64_t>(std::llround(m.triggerLowerLevelVolts() * 1e6)));
    mix(static_cast<std::uint64_t>(std::llround(m.triggerUpperLevelVolts() * 1e6)));
    mix(static_cast<std::uint64_t>(m.triggerSource()));
    mix(static_cast<std::uint64_t>(m.captureMode()));
    return h;
}

DeepTriggerConfig buildDeepTriggerConfig(const ScopeModel& m)
{
    DeepTriggerConfig cfg{};
    cfg.type = m.triggerType();
    cfg.slope = m.triggerSlope();
    cfg.pulseCondition = m.pulseCondition();
    cfg.pulseWidthSeconds = m.pulseWidthSeconds();
    cfg.levelVolts = m.triggerLevelVolts();
    cfg.lowerVolts = m.triggerLowerLevelVolts();
    cfg.upperVolts = m.triggerUpperLevelVolts();
    cfg.source = m.triggerSource();
    cfg.captureMode = m.captureMode();
    cfg.injectDemoGlitch = false; /* Keep live C3 waveform clean without synthetic vertical spike. */
    return cfg;
}

bool wantDeepCaptureForCurrentSettings()
{
    const std::size_t targetDepth = model.targetRecordLength();
    const double tb = model.secondsPerDivision();
    const double shallowSpan = static_cast<double>(kCapturePoints) / 250.0e6;
    const bool nonDefaultTrigger =
        (model.triggerType() != TriggerType::Edge) ||
        (model.triggerSource() != 0u) ||
        (model.triggerSlope() != TriggerSlope::Rising) ||
        (std::fabs(model.triggerLevelVolts()) > 1e-6) ||
        (model.captureMode() != CaptureMode::Auto);
    return deepMemoryPool().attached() &&
           ((targetDepth > kCapturePoints) || (10.0 * tb > shallowSpan) || nonDefaultTrigger);
}

void updateRollOffset(std::uint32_t nowUs)
{
    const ExternalCaptureView& active = activeCaptureView();
    const std::size_t sampleCount = (active.channelCount > 0u) ? active.channels[0].sampleCount : 0u;
    const double fs = (active.channelCount > 0u && active.channels[0].sampleRateHz > 0.0)
        ? active.channels[0].sampleRateHz : 250.0e6;
    const double recordDur = (sampleCount > 0u)
        ? std::max(1e-6, static_cast<double>(sampleCount) / fs) : 1.0;

    if (model.rollModeActive()) {
        if (g_roll_last_us != 0u) {
            const std::uint32_t dt_us = static_cast<std::uint32_t>(nowUs - g_roll_last_us);
            if (dt_us < 500000u) {
                g_roll_phase_sec += static_cast<double>(dt_us) * 1.0e-6;
            }
        }
        g_roll_phase_sec = std::fmod(g_roll_phase_sec, recordDur);
        if (g_roll_phase_sec < 0.0) g_roll_phase_sec += recordDur;
        g_roll_last_us = nowUs;
    } else if (model.secondsPerDivision() < 100e-3) {
        g_roll_phase_sec = 0.0;
        g_roll_last_us = 0u;
    } else {
        /* STOP in slow timebase (>= 100 ms/div): freeze g_roll_phase_sec cleanly. */
        g_roll_last_us = 0u;
    }

    if (model.secondsPerDivision() >= 100e-3 && sampleCount > 0u) {
        const double rawSamples = std::fmod(g_roll_phase_sec, recordDur) * fs;
        g_roll_sample_offset = static_cast<std::size_t>(std::llround(std::max(0.0, rawSamples))) % sampleCount;
    } else {
        g_roll_sample_offset = 0u;
    }
    model.setExternalRollSampleOffset(g_roll_sample_offset);
}

/* Non-blocking chunked capture state machine (never mutates a frozen STOP record!).
   Returns true when a new capture revision was committed and ingested into ScopeModel. */
bool stepAcquisition(std::uint64_t nowCycles)
{
    const bool running = model.isRunning();
    if (!running && !single_shot_armed) {
        if (deepMemoryPool().captureInProgress()) {
            deepMemoryPool().cancelStaging();
        }
        return false;
    }

    const std::size_t targetDepth = model.targetRecordLength();
    const double tb = model.secondsPerDivision();
    const std::uint64_t trigHash = computeTriggerConfigHash(model);
    const bool wantDeep = wantDeepCaptureForCurrentSettings();
    if (!wantDeep) {
        if (deepMemoryPool().captureInProgress()) {
            deepMemoryPool().cancelStaging();
        }
        deep_mode_active = false;
        deep_config_dirty = false;
        deep_last_depth = targetDepth;
        deep_last_tb = tb;
        deep_last_trig_hash = trigHash;
        ++capture_index;
        ExternalCaptureView v = captureSlot(capture_index).view;
        v.rollSampleOffset = g_roll_sample_offset;
        (void)model.ingestExternalCapture(v);
        if (single_shot_armed) {
            single_shot_armed = false;
            if (model.isRunning()) model.dispatch(UiAction::RunStop);
        }
        return true;
    }

    const bool cfgChanged = deep_config_dirty ||
                            (targetDepth != deep_last_depth) ||
                            (std::fabs(tb - deep_last_tb) > tb * 1e-6) ||
                            (trigHash != deep_last_trig_hash);
    const std::uint32_t cadence = targetDepth >= 10000000u ? 120u :
                                  (targetDepth >= 1048576u ? 24u :
                                   (targetDepth >= 65536u ? 6u : 2u));

    if (cfgChanged && deepMemoryPool().captureInProgress()) {
        deepMemoryPool().cancelStaging();
    }
    if (!deepMemoryPool().captureInProgress()) {
        const bool needShot = (!deep_mode_active) || cfgChanged || single_shot_armed || (++deep_tick_counter >= cadence);
        if (!needShot) {
            return false;
        }
        deep_tick_counter = 0u;
        deep_config_dirty = false;
        deep_last_depth = targetDepth;
        deep_last_tb = tb;
        deep_last_trig_hash = trigHash;
        const double acqClockSec = static_cast<double>(nowCycles) / static_cast<double>(freescope_timer_hz());
        const DeepTriggerConfig trigCfg = buildDeepTriggerConfig(model);
        if (!deepMemoryPool().beginChunkedCapture(
                targetDepth, tb, ++deep_revision, trigCfg, acqClockSec)) {
            return false;
        }
    }

    /* Bounded ~65k-sample chunk per UI tick (~6-8 ms on Cortex-A9): keeps UI 55-65+ FPS and
       SCPI < 25 ms even during 4-channel 10 Mpts DDR3 captures! */
    constexpr std::size_t kChunkSamples = 65536u;
    if (deepMemoryPool().stepChunkedCapture(kChunkSamples)) {
        deep_mode_active = true;
        ExternalCaptureView v = deepMemoryPool().captureView();
        v.rollSampleOffset = g_roll_sample_offset;
        (void)model.ingestExternalCapture(v);
        if (single_shot_armed && deepMemoryPool().revision() > single_armed_rev) {
            single_shot_armed = false;
            if (model.isRunning()) model.dispatch(UiAction::RunStop);
        }
        return true;
    }
    return false;
}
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
 * Sprint 5 optimizations:
 *  - NEON 16-sample vectorized signed->Y + adjacent [lo, hi] span extraction (5 NEON ops / 16 pts)
 *  - L1-resident 256-column micro-tiling (8 KiB mono / 16 KiB 4-level / 24 KiB 8-level < 32 KiB L1D)
 *  - Delta-only DDR pixel writes (cur & ~prev) for non-overlay panes + 32x32 L1-tiled composite
 *  - True 4-level (2-bit) and 8-level (3-bit) bit-sliced Digital Phosphor (DPO) accumulation
 *    (9 bitwise ops / 32 pixels saturating increment + 7 bitwise ops parallel frame decay). */
void runWavesBench(char* response, std::size_t capacity)
{
    static std::int8_t adc_buf[4][2048] __attribute__((aligned(32)));
    static std::uint32_t cur_plane[4][1024][8] __attribute__((aligned(32)));
    static std::uint32_t prev_plane[4][1024][8] __attribute__((aligned(32)));
    static std::uint32_t dpo_hi[4][1024][8] __attribute__((aligned(32)));
    static std::uint32_t dpo_b2[4][1024][8] __attribute__((aligned(32)));
    static std::uint16_t trig_offs[512] __attribute__((aligned(32)));
    const auto& cap = captureSlot(capture_index);
    for (std::size_t ch = 0u; ch < 4u; ++ch) {
        const auto& src = cap.view.channels[ch];
        if (src.samples == nullptr || src.sampleCount == 0u) {
            std::memset(adc_buf[ch], 0, sizeof(adc_buf[ch]));
            continue;
        }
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

    auto plotColumnBitSpan = [](std::uint32_t col[8], unsigned lo, unsigned hi) __attribute__((always_inline)) {
        const unsigned w0 = lo >> 5u;
        const unsigned w1 = hi >> 5u;
        const unsigned b0 = lo & 31u;
        const unsigned b1 = hi & 31u;
        if (__builtin_expect(w0 == w1, 1)) {
            col[w0] |= (~0u << b0) & (~0u >> (31u - b1));
        } else {
            col[w0] |= (~0u << b0);
            for (unsigned w = w0 + 1u; w < w1; ++w) col[w] = 0xFFFFFFFFu;
            col[w1] |= (~0u >> (31u - b1));
        }
    };

    auto plotDpo4BitSpan = [](std::uint32_t loPlane[8], std::uint32_t hiPlane[8],
                              unsigned lo, unsigned hi) __attribute__((always_inline)) {
        auto addWord = [&](unsigned w, std::uint32_t hit) __attribute__((always_inline)) {
            const std::uint32_t oldLo = loPlane[w];
            const std::uint32_t oldHi = hiPlane[w];
            const std::uint32_t newHi = oldHi | (oldLo & hit);
            const std::uint32_t newLo = (oldLo ^ hit) | (oldHi & oldLo);
            loPlane[w] = newLo;
            hiPlane[w] = newHi;
        };
        const unsigned w0 = lo >> 5u;
        const unsigned w1 = hi >> 5u;
        const unsigned b0 = lo & 31u;
        const unsigned b1 = hi & 31u;
        if (__builtin_expect(w0 == w1, 1)) {
            addWord(w0, (~0u << b0) & (~0u >> (31u - b1)));
        } else {
            addWord(w0, ~0u << b0);
            for (unsigned w = w0 + 1u; w < w1; ++w) addWord(w, 0xFFFFFFFFu);
            addWord(w1, ~0u >> (31u - b1));
        }
    };

    auto plotDpo8BitSpan = [](std::uint32_t b0Plane[8], std::uint32_t b1Plane[8], std::uint32_t b2Plane[8],
                              unsigned lo, unsigned hi) __attribute__((always_inline)) {
        auto addWord = [&](unsigned w, std::uint32_t hit) __attribute__((always_inline)) {
            const std::uint32_t b0 = b0Plane[w];
            const std::uint32_t b1 = b1Plane[w];
            const std::uint32_t b2 = b2Plane[w];
            const std::uint32_t inc = hit & ~(b0 & b1 & b2);
            const std::uint32_t c0 = b0 & inc;
            const std::uint32_t c1 = b1 & c0;
            b0Plane[w] = b0 ^ inc;
            b1Plane[w] = b1 ^ c0;
            b2Plane[w] = b2 ^ c1;
        };
        const unsigned w0 = lo >> 5u;
        const unsigned w1 = hi >> 5u;
        const unsigned b0 = lo & 31u;
        const unsigned b1 = hi & 31u;
        if (__builtin_expect(w0 == w1, 1)) {
            addWord(w0, (~0u << b0) & (~0u >> (31u - b1)));
        } else {
            addWord(w0, ~0u << b0);
            for (unsigned w = w0 + 1u; w < w1; ++w) addWord(w, 0xFFFFFFFFu);
            addWord(w1, ~0u >> (31u - b1));
        }
    };

    /* dpoLevels: 0 = monochrome, 4 = 2-bit 4-level DPO, 8 = 3-bit 8-level DPO. */
    auto benchAccum = [&](std::size_t numCh, std::size_t pts, int wavesPerFrame,
                          unsigned dpoLevels, bool overlayPane,
                          std::uint32_t& outPerWaveNs, std::uint32_t& outWfms60Hz,
                          std::uint32_t& outOhUs) {
        constexpr int paneY0 = 120;
        const std::uint16_t lut4[4][4] = {
            {0x0000u, 0x6300u, 0xFFE0u, 0xFFF2u},
            {0x0000u, 0x1321u, 0x3786u, 0xBFDAu},
            {0x0000u, 0x6180u, 0xFB40u, 0xFDB2u},
            {0x0000u, 0x3258u, 0x8CBFu, 0xDF1Fu},
        };
        const std::uint16_t lut8[4][8] = {
            {0x0000u, 0x3180u, 0x6300u, 0x94A0u, 0xC620u, 0xFFE0u, 0xFFEAu, 0xFFF7u},
            {0x0000u, 0x0980u, 0x1321u, 0x1CC2u, 0x2664u, 0x3786u, 0x7FB0u, 0xCFFBu},
            {0x0000u, 0x30C0u, 0x6180u, 0x9240u, 0xC300u, 0xFB40u, 0xFC8Au, 0xFE76u},
            {0x0000u, 0x192Cu, 0x3258u, 0x4B85u, 0x64B2u, 0x8CBFu, 0xB5DFu, 0xE79Fu},
        };
        const std::size_t xStep = pts <= 256u ? 4u : 1u;
        const std::size_t paneWidthPx = pts * xStep;
        for (std::size_t ch = 0u; ch < numCh; ++ch) {
            std::memset(cur_plane[ch], 0, pts * 32u);
            std::memset(prev_plane[ch], 0, pts * 32u);
            if (dpoLevels >= 4u) std::memset(dpo_hi[ch], 0, pts * 32u);
            if (dpoLevels >= 8u) std::memset(dpo_b2[ch], 0, pts * 32u);
        }

        /* A) L1-resident 256-col micro-tiled NEON-fused accumulation:
         *    256 cols x 32 B = 8 KiB (mono), 16 KiB (4-level), 24 KiB (8-level) — 100% L1D hot! */
        const std::uint64_t w0 = freescope_timer_cycles();
        for (int w = 0; w < wavesPerFrame; ++w) {
            const int off = neonFindRisingTrigger(adc_buf[0] + (w & 63), pts, -2, 2);
            trig_offs[w] = static_cast<std::uint16_t>(off > 0 ? (static_cast<unsigned>(off) & 255u) : 0u);
        }
        const std::size_t chunkPts = std::min<std::size_t>(pts, 256u);
        const uint8x16_t v127 = vdupq_n_u8(127u);
        std::uint8_t loBuf[16] __attribute__((aligned(16)));
        std::uint8_t hiBuf[16] __attribute__((aligned(16)));
        for (std::size_t ch = 0u; ch < numCh; ++ch) {
            std::uint32_t (*__restrict__ pl)[8] = cur_plane[ch];
            std::uint32_t (*__restrict__ hiPl)[8] = dpo_hi[ch];
            std::uint32_t (*__restrict__ b2Pl)[8] = dpo_b2[ch];
            const std::int8_t* const chBuf = adc_buf[ch];
            for (std::size_t pStart = 0u; pStart < pts; pStart += chunkPts) {
                const std::size_t pEnd = std::min<std::size_t>(pts, pStart + chunkPts);
                for (int w = 0; w < wavesPerFrame; ++w) {
                    const std::int8_t* __restrict__ s = chBuf + trig_offs[w];
                    std::uint8_t seedY = static_cast<std::uint8_t>(127 - static_cast<int>(s[pStart > 0u ? pStart - 1u : 0u]));
                    uint8x16_t vPrev = vdupq_n_u8(seedY);
                    std::size_t p = pStart;
                    for (; p + 16u <= pEnd; p += 16u) {
                        const uint8x16_t vRaw = vreinterpretq_u8_s8(vld1q_s8(s + p));
                        const uint8x16_t vY = vsubq_u8(v127, vRaw);
                        const uint8x16_t vShift = vextq_u8(vPrev, vY, 15);
                        vst1q_u8(loBuf, vminq_u8(vY, vShift));
                        vst1q_u8(hiBuf, vmaxq_u8(vY, vShift));
                        vPrev = vY;
                        if (dpoLevels == 0u) {
                            for (std::size_t k = 0u; k < 16u; ++k) {
                                plotColumnBitSpan(pl[p + k], loBuf[k], hiBuf[k]);
                            }
                        } else if (dpoLevels == 4u) {
                            for (std::size_t k = 0u; k < 16u; ++k) {
                                plotDpo4BitSpan(pl[p + k], hiPl[p + k], loBuf[k], hiBuf[k]);
                            }
                        } else {
                            for (std::size_t k = 0u; k < 16u; ++k) {
                                plotDpo8BitSpan(pl[p + k], hiPl[p + k], b2Pl[p + k], loBuf[k], hiBuf[k]);
                            }
                        }
                    }
                    unsigned prevY = p > pStart ? static_cast<unsigned>(127 - static_cast<int>(s[p - 1u])) : seedY;
                    for (; p < pEnd; ++p) {
                        const unsigned y = static_cast<unsigned>(127 - static_cast<int>(s[p]));
                        const unsigned lo = y < prevY ? y : prevY;
                        const unsigned hi = y > prevY ? y : prevY;
                        if (dpoLevels == 0u) plotColumnBitSpan(pl[p], lo, hi);
                        else if (dpoLevels == 4u) plotDpo4BitSpan(pl[p], hiPl[p], lo, hi);
                        else plotDpo8BitSpan(pl[p], hiPl[p], b2Pl[p], lo, hi);
                        prevY = y;
                    }
                }
            }
        }
        const std::uint64_t w1 = freescope_timer_cycles();
        const std::uint64_t wave_total_ns = (w1 - w0) * 1000000000ULL / hz;
        outPerWaveNs = static_cast<std::uint32_t>(wave_total_ns / static_cast<std::uint64_t>(wavesPerFrame));

        /* B) 32x32 L1-tiled 60 Hz DDR composite + delta writes + coalesced dirty-row cache clean + decay */
        const std::uint64_t oh0 = freescope_timer_cycles();
        std::uint32_t overlayDirtyBands[8]{};
        const bool deltaDraw = (!overlayPane || numCh == 1u);
        for (std::size_t ch = 0u; ch < numCh; ++ch) {
            const int px0 = overlayPane ? 74 : ((ch & 1u) ? (74 + static_cast<int>(paneWidthPx)) : 74);
            const int py0 = overlayPane ? paneY0 : (paneY0 + ((ch >> 1u) ? 420 : 0));
            const std::uint16_t color = lut4[ch][2];
            std::uint32_t (*__restrict__ curPl)[8] = cur_plane[ch];
            std::uint32_t (*__restrict__ prevPl)[8] = prev_plane[ch];
            std::uint32_t (*__restrict__ hiPl)[8] = dpo_hi[ch];
            std::uint32_t (*__restrict__ b2Pl)[8] = dpo_b2[ch];
            FreescopeCacheRange ranges[256];
            std::size_t rangeCount = 0u;
            for (unsigned word = 0u; word < 8u; ++word) {
                std::uint32_t bandAny = 0u;
                for (std::size_t p = 0u; p < pts; ++p) {
                    if (dpoLevels == 8u) bandAny |= curPl[p][word] | hiPl[p][word] | b2Pl[p][word];
                    else if (dpoLevels == 4u) bandAny |= curPl[p][word] | hiPl[p][word];
                    else bandAny |= curPl[p][word] | prevPl[p][word];
                }
                if (bandAny == 0u) continue;
                const int bandY = py0 + static_cast<int>(word * 32u);
                for (std::size_t tile = 0u; tile < pts; tile += 32u) {
                    const std::size_t tileEnd = std::min<std::size_t>(pts, tile + 32u);
                    for (std::size_t p = tile; p < tileEnd; ++p) {
                        const int x = px0 + static_cast<int>(p * xStep);
                        if (dpoLevels == 0u) {
                            const std::uint32_t cur = curPl[p][word];
                            const std::uint32_t prev = prevPl[p][word];
                            if ((cur | prev) == 0u) continue;
                            std::uint32_t erase = prev & ~cur;
                            while (erase != 0u) {
                                const unsigned bit = static_cast<unsigned>(__builtin_ctz(erase));
                                erase &= (erase - 1u);
                                const std::size_t idx = static_cast<std::size_t>(bandY + static_cast<int>(bit)) * kWidth + static_cast<std::size_t>(x);
                                framebuffer[idx] = background[idx];
                            }
                            std::uint32_t draw = deltaDraw ? (cur & ~prev) : cur;
                            while (draw != 0u) {
                                const unsigned bit = static_cast<unsigned>(__builtin_ctz(draw));
                                draw &= (draw - 1u);
                                const std::size_t idx = static_cast<std::size_t>(bandY + static_cast<int>(bit)) * kWidth + static_cast<std::size_t>(x);
                                framebuffer[idx] = color;
                            }
                            prevPl[p][word] = cur;
                            curPl[p][word] = 0u;
                        } else if (dpoLevels == 4u) {
                            const std::uint32_t loW = curPl[p][word];
                            const std::uint32_t hiW = hiPl[p][word];
                            std::uint32_t any = loW | hiW;
                            if (any == 0u) continue;
                            while (any != 0u) {
                                const unsigned bit = static_cast<unsigned>(__builtin_ctz(any));
                                any &= (any - 1u);
                                const unsigned lvl = ((hiW >> bit) & 1u) * 2u + ((loW >> bit) & 1u);
                                const std::size_t idx = static_cast<std::size_t>(bandY + static_cast<int>(bit)) * kWidth + static_cast<std::size_t>(x);
                                framebuffer[idx] = lut4[ch][lvl];
                            }
                            hiPl[p][word] = hiW & loW;
                            curPl[p][word] = hiW ^ loW;
                        } else {
                            const std::uint32_t b0W = curPl[p][word];
                            const std::uint32_t b1W = hiPl[p][word];
                            const std::uint32_t b2W = b2Pl[p][word];
                            const std::uint32_t nz = b0W | b1W | b2W;
                            if (nz == 0u) continue;
                            std::uint32_t any = nz;
                            while (any != 0u) {
                                const unsigned bit = static_cast<unsigned>(__builtin_ctz(any));
                                any &= (any - 1u);
                                const unsigned lvl = (((b2W >> bit) & 1u) << 2u) |
                                                     (((b1W >> bit) & 1u) << 1u) |
                                                     ((b0W >> bit) & 1u);
                                const std::size_t idx = static_cast<std::size_t>(bandY + static_cast<int>(bit)) * kWidth + static_cast<std::size_t>(x);
                                framebuffer[idx] = lut8[ch][lvl];
                            }
                            const std::uint32_t br0 = ~b0W & nz;
                            const std::uint32_t br1 = ~b1W & br0;
                            curPl[p][word] = b0W ^ nz;
                            hiPl[p][word] = b1W ^ br0;
                            b2Pl[p][word] = b2W ^ br1;
                        }
                    }
                }
                if (overlayPane) {
                    overlayDirtyBands[word] |= bandAny;
                } else {
                    std::uint32_t cleanBits = bandAny;
                    while (cleanBits != 0u) {
                        const unsigned bit = static_cast<unsigned>(__builtin_ctz(cleanBits));
                        cleanBits &= (cleanBits - 1u);
                        ranges[rangeCount++] = {
                            framebuffer + static_cast<std::size_t>(bandY + static_cast<int>(bit)) * kWidth + static_cast<std::size_t>(px0),
                            paneWidthPx * sizeof(std::uint16_t)};
                    }
                }
            }
            if (!overlayPane && rangeCount != 0u) {
                freescope_cache_clean_ranges(ranges, rangeCount);
            }
        }
        if (overlayPane) {
            FreescopeCacheRange ranges[256];
            std::size_t rangeCount = 0u;
            for (unsigned word = 0u; word < 8u; ++word) {
                std::uint32_t cleanBits = overlayDirtyBands[word];
                const int bandY = paneY0 + static_cast<int>(word * 32u);
                while (cleanBits != 0u) {
                    const unsigned bit = static_cast<unsigned>(__builtin_ctz(cleanBits));
                    cleanBits &= (cleanBits - 1u);
                    ranges[rangeCount++] = {
                        framebuffer + static_cast<std::size_t>(bandY + static_cast<int>(bit)) * kWidth + 74u,
                        paneWidthPx * sizeof(std::uint16_t)};
                }
            }
            if (rangeCount != 0u) freescope_cache_clean_ranges(ranges, rangeCount);
        }
        const std::uint64_t oh1 = freescope_timer_cycles();
        const std::uint64_t overhead_us = (oh1 - oh0) * 1000000ULL / hz;
        outOhUs = static_cast<std::uint32_t>(overhead_us);

        const std::uint64_t budget_us = overhead_us < 16667ULL ? (16667ULL - overhead_us) : 0ULL;
        const std::uint64_t waves_per_60hz_frame = outPerWaveNs > 0u ? (budget_us * 1000ULL / outPerWaveNs) : 0ULL;
        outWfms60Hz = static_cast<std::uint32_t>(waves_per_60hz_frame * 60ULL);
    };

    std::uint32_t ns1_256 = 0u, wfms1_256 = 0u, oh1_256 = 0u;
    std::uint32_t ns1_1024 = 0u, wfms1_1024 = 0u, oh1_1024 = 0u;
    std::uint32_t ns4_512 = 0u, wfms4_512 = 0u, oh4_512 = 0u;
    std::uint32_t ns4_1024 = 0u, wfms4_1024 = 0u, oh4_1024 = 0u;
    std::uint32_t ns4_dpo4 = 0u, wfms4_dpo4 = 0u, oh4_dpo4 = 0u;
    std::uint32_t ns4_dpo8 = 0u, wfms4_dpo8 = 0u, oh4_dpo8 = 0u;
    benchAccum(1u, 256u, 512, 0u, true, ns1_256, wfms1_256, oh1_256);
    benchAccum(1u, 1024u, 256, 0u, true, ns1_1024, wfms1_1024, oh1_1024);
    benchAccum(4u, 512u, 128, 0u, false, ns4_512, wfms4_512, oh4_512);
    benchAccum(4u, 1024u, 128, 0u, true, ns4_1024, wfms4_1024, oh4_1024);
    benchAccum(4u, 1024u, 128, 4u, true, ns4_dpo4, wfms4_dpo4, oh4_dpo4);
    benchAccum(4u, 1024u, 128, 8u, true, ns4_dpo8, wfms4_dpo8, oh4_dpo8);

    /* Restore clean UI framebuffer */
    last_ui_revision = ~std::uint64_t{0};
    refreshFrame();
    std::snprintf(response, capacity,
        "OK t=%lu w1_256=%lu w1k=%lu w4_512=%lu w4k=%lu dpo4=%lu dpo8=%lu oh=%lu/%lu/%lu/%lu\n",
        static_cast<unsigned long>(trig_ns),
        static_cast<unsigned long>(wfms1_256),
        static_cast<unsigned long>(wfms1_1024),
        static_cast<unsigned long>(wfms4_512),
        static_cast<unsigned long>(wfms4_1024),
        static_cast<unsigned long>(wfms4_dpo4),
        static_cast<unsigned long>(wfms4_dpo8),
        static_cast<unsigned long>(oh4_512),
        static_cast<unsigned long>(oh4_1024),
        static_cast<unsigned long>(oh4_dpo4),
        static_cast<unsigned long>(oh4_dpo8));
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
        single_armed_rev = deepMemoryPool().revision();
        deep_config_dirty = true;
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
    if (std::strcmp(command, "UI:MATH OFF") == 0) {
        model.configureMath(false, model.mathOperation(), model.mathSourceA(), model.mathSourceB());
        return true;
    }
    if (std::strcmp(command, "UI:HELP") == 0) {
        static constexpr const char* kHelp[10] = {
            "Vertical: tap values for keypad, drag C1-C4 cards to split/overlay panes",
            "Horizontal: wheel/drag pane for timebase & position, drag Zoom handles",
            "Trigger: drag right-edge T badge directly or tap Level for keypad",
            "Acquisition: Sample / PeakDetect / HighRes / Average + History frame",
            "Measurement: Add up to 8 live metrics, tap x to delete or Clear all",
            "Cursor: drag X1/X2 and Y1/Y2 directly on the active cursor pane",
            "Spectrum: live 1024-pt dBV FFT on selected channel with adjustable Span",
            "Save/Recall: store and recall up to 3 complete oscilloscope setups",
            "Settings: Waveform/Grid intensity, Digital Phosphor Persistence & Dots",
            "Math: real-time Add/Sub/Mul/Invert/FFT trace M1 on selected sources",
        };
        const int pIdx = std::clamp(static_cast<int>(model.page()), 0, 9);
        model.showInfoToast(kHelp[pIdx]);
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
        model.captureRefWaveform();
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

void publishUi()
{
    static char ui_buf[FREESCOPE_AMP_UI_JSON_BYTES];
    static char last_ui_buf[FREESCOPE_AMP_UI_JSON_BYTES];
    static std::size_t last_ui_len = 0u;
    static std::uint64_t last_ui_hash = 0u;
    const std::size_t len = freescope::amp::buildUiJson(model, ui_buf, sizeof(ui_buf));
    if (len == 0u) return;
    std::uint64_t h = 1469598103934665603ULL;
    for (std::size_t i = 0u; i < len; ++i) {
        h ^= static_cast<std::uint8_t>(ui_buf[i]);
        h *= 1099511628211ULL;
    }
    if (len == last_ui_len && h == last_ui_hash && std::memcmp(ui_buf, last_ui_buf, len) == 0) {
        return; /* Byte-identical UI snapshot: skip IPC publish & CPU1 WebSocket broadcast! */
    }
    if (freescope_amp_ui_publish(ipc, ui_buf, len)) {
        std::memcpy(last_ui_buf, ui_buf, len);
        last_ui_len = len;
        last_ui_hash = h;
    }
}

void publishWave(std::uint32_t timestampUs)
{
    FreescopeAmpWaveSlot wave{};
    const auto demo = model.busConfig().demo && model.busConfig().enabled ?
        model.busDemoCapture() : ExternalCaptureView{};
    const ExternalCaptureView& captureView = demo.channelCount != 0u ? demo : activeCaptureView();
    wave.seq = ipc->wave_seq + 1u;
    wave.timestamp_us = timestampUs;
    wave.model_revision = static_cast<std::uint32_t>(model.revision());
    wave.waveform_revision = static_cast<std::uint32_t>(model.waveformRevision());
    const double activeRate = captureView.channelCount > 0u && captureView.channels[0].sampleRateHz > 0.0
        ? captureView.channels[0].sampleRateHz : 250000000.0;
    wave.sample_rate_hz = static_cast<std::uint64_t>(std::llround(activeRate));
    wave.timebase_ns_div = static_cast<std::uint32_t>(model.secondsPerDivision() * 1.0e9);
    wave.trig_level_uv = static_cast<std::int32_t>(model.triggerLevelVolts() * 1.0e6);
    wave.acq_mode = model.isRunning() ? 1u : 0u;
    wave.trig_source = static_cast<std::uint8_t>(model.triggerSource());
    wave.trig_edge = model.triggerRisingEdge() ? 0u : 1u;
    wave.selected_channel = static_cast<std::uint8_t>(model.selectedChannelIndex());
    wave.menu_open = model.menuOpen() ? 1u : 0u;
    wave.cursor_enabled = model.cursorsEnabled() ? 1u : 0u;
    wave.zoom_active = model.zoomState().active ? 1u : 0u;
    wave.meas_enabled = model.resultTableVisible() ? 1u : 0u;
    wave.point_count = FREESCOPE_AMP_POINTS;
    const double first_time = model.screenTime(0.0);
    const double time_span = model.screenTime(1.0) - first_time;
    static constexpr double kProbeMults[4] = {1.0, 10.0, 100.0, 1000.0};
    static constexpr unsigned kProbeInts[4] = {1u, 10u, 100u, 1000u};
    std::uint8_t enabled_count = 0u;
    static std::int32_t avg_q8[4][FREESCOPE_AMP_POINTS]{};
    static std::uint32_t avg_count = 0u;
    static std::uint64_t avg_last_hash = 0u;
    static std::uint64_t avg_last_wave_rev = ~std::uint64_t{0};
    static std::int16_t env_lo[4][FREESCOPE_AMP_POINTS / 2u];
    static std::int16_t env_hi[4][FREESCOPE_AMP_POINTS / 2u];
    static std::uint8_t env_valid[4][FREESCOPE_AMP_POINTS / 2u];
    static std::uint64_t env_last_hash = 0u;
    static std::int16_t z_env_lo[4][FREESCOPE_AMP_ZOOM_POINTS / 2u];
    static std::int16_t z_env_hi[4][FREESCOPE_AMP_ZOOM_POINTS / 2u];
    static std::uint8_t z_env_valid[4][FREESCOPE_AMP_ZOOM_POINTS / 2u];
    static std::uint64_t z_env_last_hash = 0u;
    const AcquisitionMode acq_mode = model.acquisitionMode();
    const bool high_res = (acq_mode == AcquisitionMode::HighRes);
    const bool peak_det = (acq_mode == AcquisitionMode::PeakDetect);
    const bool env_mode = (acq_mode == AcquisitionMode::Envelope);
    const bool avg_mode = (acq_mode == AcquisitionMode::Average);
    const bool roll_cyclic = (model.secondsPerDivision() >= 100e-3);
    /* Axis-only hash: STOP, menu open, or toast MUST NOT reset Envelope or Average history! */
    std::uint64_t axis_hash = 1469598103934665603ULL;
    auto mixHash = [&](std::uint64_t v) { axis_hash ^= v; axis_hash *= 1099511628211ULL; };
    mixHash(static_cast<std::uint64_t>(acq_mode));
    mixHash(static_cast<std::uint64_t>(std::llround(model.secondsPerDivision() * 1e12)));
    mixHash(static_cast<std::uint64_t>(std::llround(model.horizontalPositionDivisions() * 1e4)));
    mixHash(static_cast<std::uint64_t>(std::llround(model.triggerDelaySeconds() * 1e12)));
    mixHash(static_cast<std::uint64_t>(model.persistenceGeneration()));
    for (std::size_t ch = 0u; ch < 4u; ++ch) {
        const auto& c = model.channels()[ch];
        mixHash(c.enabled ? 1ULL : 0ULL);
        mixHash(static_cast<std::uint64_t>(std::llround(c.voltsPerDivision * 1e6)));
        mixHash(static_cast<std::uint64_t>(std::llround(c.offsetVolts * 1e6)));
        mixHash(static_cast<std::uint64_t>(std::llround(c.offsetDivisions * 1e4)));
        mixHash(static_cast<std::uint64_t>(c.coupling));
        mixHash(c.invert ? 1ULL : 0ULL);
        mixHash(static_cast<std::uint64_t>(c.probeRatioIndex));
    }
    if (!env_mode || axis_hash != env_last_hash) {
        std::memset(env_valid, 0, sizeof(env_valid));
        env_last_hash = axis_hash;
    }
    std::uint64_t z_axis_hash = axis_hash;
    {
        const auto& zs = model.zoomState();
        z_axis_hash ^= (zs.active ? 1ULL : 0ULL); z_axis_hash *= 1099511628211ULL;
        z_axis_hash ^= static_cast<std::uint64_t>(std::llround(zs.centerFraction * 1e5)); z_axis_hash *= 1099511628211ULL;
        z_axis_hash ^= static_cast<std::uint64_t>(std::llround(zs.widthFraction * 1e5)); z_axis_hash *= 1099511628211ULL;
    }
    if (!env_mode || !model.zoomState().active || z_axis_hash != z_env_last_hash) {
        std::memset(z_env_valid, 0, sizeof(z_env_valid));
        z_env_last_hash = z_axis_hash;
    }
    if (!avg_mode || axis_hash != avg_last_hash) {
        avg_count = 0u;
        avg_last_hash = axis_hash;
        avg_last_wave_rev = ~std::uint64_t{0};
    }
    const bool avg_new_capture = avg_mode && (captureView.revision != avg_last_wave_rev);
    const std::uint32_t avg_n = avg_mode ? std::max<std::uint32_t>(2u, static_cast<std::uint32_t>(model.averageCount())) : 1u;
    if (avg_new_capture && model.isRunning() && avg_count < avg_n) ++avg_count;
    const std::uint32_t avg_eff = avg_count > 0u ? avg_count : 1u;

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
        const auto& source = captureView.channels[ch];
        if (state.coupling == Coupling::GND) {
            wave.meas_freq_hz[ch] = 0;
            wave.meas_vpp_uv[ch] = 0;
            wave.meas_rms_uv[ch] = 0;
            wave.meas_mean_uv[ch] = 0;
            const auto gnd16 = static_cast<std::int16_t>(std::clamp<int>(
                static_cast<int>(std::lround(state.offsetDivisions * 5000.0)), -32767, 32767));
            const auto gnd8 = static_cast<std::int8_t>(std::clamp<int>(
                static_cast<int>(std::lround(state.offsetDivisions * 25.0)), -128, 127));
            for (std::size_t p = 0u; p < FREESCOPE_AMP_POINTS; ++p) {
                wave.samples16[ch][p] = gnd16;
                wave.samples[ch][p] = gnd8;
            }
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
        /* Full-precision Q16 affine + linear interpolation / HighRes / PeakDetect / Average / Envelope:
           samples16 (+/-25000 = +/-5 div, 5000 codes/div) for smooth Web display,
           samples (+/-125 = +/-5 div) for legacy int8 TCP/UDP stream compatibility. */
        const double ac_remove = state.coupling == Coupling::AC ? source.measurements.meanVolts : 0.0;
        const double sample_gain16 = ((source.voltsPerCode / 256.0) / state.voltsPerDivision * sign) * 5000.0;
        const double sample_bias16 = (((source.offsetVolts - ac_remove + state.offsetVolts) / state.voltsPerDivision) * sign + state.offsetDivisions) * 5000.0;
        const std::int64_t gain16_q16 = static_cast<std::int64_t>(std::llround(sample_gain16 * 65536.0));
        const std::int64_t bias16_q16 = static_cast<std::int64_t>(std::llround(sample_bias16 * 65536.0)) + 32768;
        const double first_pos = (captureView.triggerTimeSeconds + first_time) * source.sampleRateHz -
                                 static_cast<double>(source.firstSample);
        const double step_pos = (time_span > 0.0 ? time_span : (static_cast<double>(source.sampleCount) / source.sampleRateHz)) *
                                source.sampleRateHz / static_cast<double>(FREESCOPE_AMP_POINTS - 1u);
        std::int64_t pos_q16 = static_cast<std::int64_t>(std::llround(first_pos * 65536.0));
        const std::int64_t step_q16 = static_cast<std::int64_t>(std::llround(step_pos * 65536.0));
        const std::size_t sample_count = source.sampleCount;
        const std::size_t max_idx = sample_count - 1u;
        const std::int64_t max_q16 = static_cast<std::int64_t>(max_idx) << 16;
        const std::int64_t record_q16 = static_cast<std::int64_t>(sample_count) << 16;
        const std::size_t roll_off = g_roll_sample_offset % sample_count;
        const std::int16_t* __restrict__ src_samples = source.samples;
        std::int16_t* __restrict__ dst16 = wave.samples16[ch];
        std::int8_t* __restrict__ dst8 = wave.samples[ch];
        auto wrapQ16 = [&](std::int64_t q) -> std::int64_t {
            if (record_q16 <= 0) return 0;
            std::int64_t r = q % record_q16;
            return r < 0 ? (r + record_q16) : r;
        };
        auto wrapIdx = [&](std::size_t idx) -> std::size_t {
            if (roll_off == 0u && idx < sample_count) return idx;
            return (idx + roll_off) % sample_count;
        };
        auto readSrc = [&](std::size_t idx) -> std::int32_t {
            const std::size_t wIdx = wrapIdx(idx);
            if (!high_res || wIdx < 4u || wIdx + 4u > max_idx) {
                return static_cast<std::int32_t>(src_samples[wIdx]);
            }
            /* 9-tap zero-phase Gaussian/binomial low-pass filter for High Res mode. */
            return (static_cast<std::int32_t>(src_samples[wIdx - 4u]) +
                    static_cast<std::int32_t>(src_samples[wIdx - 3u]) * 8 +
                    static_cast<std::int32_t>(src_samples[wIdx - 2u]) * 28 +
                    static_cast<std::int32_t>(src_samples[wIdx - 1u]) * 56 +
                    static_cast<std::int32_t>(src_samples[wIdx]) * 70 +
                    static_cast<std::int32_t>(src_samples[wIdx + 1u]) * 56 +
                    static_cast<std::int32_t>(src_samples[wIdx + 2u]) * 28 +
                    static_cast<std::int32_t>(src_samples[wIdx + 3u]) * 8 +
                    static_cast<std::int32_t>(src_samples[wIdx + 4u]) + 128) >> 8;
        };
        const bool isDeepOwned = deepMemoryPool().ownsChannelPointer(ch, src_samples);
        auto queryDeepCyclic = [&](std::size_t i0, std::size_t i1) -> DeepMinMax {
            if (roll_off == 0u && i0 <= i1 && i1 < sample_count) {
                return deepMemoryPool().queryMinMax(ch, i0, i1);
            }
            const std::size_t wf = wrapIdx(i0);
            const std::size_t wl = wrapIdx(i1);
            if (wf <= wl) {
                return deepMemoryPool().queryMinMax(ch, wf, wl);
            }
            const DeepMinMax a = deepMemoryPool().queryMinMax(ch, wf, max_idx);
            const DeepMinMax b = deepMemoryPool().queryMinMax(ch, 0u, wl);
            return {a.lo < b.lo ? a.lo : b.lo, a.hi > b.hi ? a.hi : b.hi};
        };
        auto interpAt = [&](std::int64_t q16, std::int64_t curStepQ16) -> std::int32_t {
            if (!high_res && !roll_cyclic && roll_off == 0u && curStepQ16 <= 32768 &&
                model.secondsPerDivision() <= 50e-9 && sample_count >= 8u) {
                return dsp::sampleSinc8Q14(src_samples, sample_count, q16);
            }
            const std::size_t i0 = static_cast<std::size_t>(q16 >> 16) % sample_count;
            const std::size_t i1 = roll_cyclic ? ((i0 + 1u) % sample_count) : (i0 < max_idx ? (i0 + 1u) : max_idx);
            const std::int64_t frac = static_cast<std::int64_t>(q16 & 0xFFFF);
            const std::int64_t v0 = readSrc(i0);
            const std::int64_t v1 = readSrc(i1);
            return static_cast<std::int32_t>(v0 + (((v1 - v0) * frac) >> 16));
        };
        auto evalPairMinMax = [&](std::int64_t startQ16, std::int64_t stepQ) -> DeepMinMax {
            const std::int64_t spanQ = stepQ > 0 ? stepQ * 2 : 0;
            if (stepQ <= 65536) {
                const std::int64_t p0 = roll_cyclic ? wrapQ16(startQ16) : std::clamp<std::int64_t>(startQ16, 0, max_q16);
                const std::int64_t pMid = roll_cyclic ? wrapQ16(startQ16 + stepQ) : std::clamp<std::int64_t>(startQ16 + stepQ, 0, max_q16);
                const std::int64_t pEnd = roll_cyclic ? wrapQ16(startQ16 + spanQ) : std::clamp<std::int64_t>(startQ16 + spanQ, 0, max_q16);
                const std::int32_t v0 = interpAt(p0, stepQ);
                const std::int32_t v1 = interpAt(pMid, stepQ);
                const std::int32_t v2 = interpAt(pEnd, stepQ);
                std::int32_t lo = std::min<std::int32_t>(v0, std::min<std::int32_t>(v1, v2));
                std::int32_t hi = std::max<std::int32_t>(v0, std::max<std::int32_t>(v1, v2));
                /* Fold ONLY integer sample indices strictly inside [startQ16, startQ16 + 2*stepQ]! */
                const std::int64_t unClampedEnd = startQ16 + spanQ;
                const std::int64_t intStart = (startQ16 + 65535) >> 16;
                const std::int64_t intEnd = unClampedEnd >> 16;
                for (std::int64_t k = intStart; k <= intEnd; ++k) {
                    if (!roll_cyclic && (k < 0 || k > static_cast<std::int64_t>(max_idx))) continue;
                    const std::size_t idx = roll_cyclic
                        ? static_cast<std::size_t>(((k % static_cast<std::int64_t>(sample_count)) + static_cast<std::int64_t>(sample_count)) % static_cast<std::int64_t>(sample_count))
                        : static_cast<std::size_t>(k);
                    const std::int32_t vk = static_cast<std::int32_t>(src_samples[wrapIdx(idx)]);
                    if (vk < lo) lo = vk;
                    if (vk > hi) hi = vk;
                }
                return {static_cast<std::int16_t>(std::clamp<std::int32_t>(lo, -32767, 32767)),
                        static_cast<std::int16_t>(std::clamp<std::int32_t>(hi, -32767, 32767))};
            }
            std::size_t i0 = 0u, i1 = 0u;
            if (roll_cyclic) {
                const std::int64_t w0 = wrapQ16(startQ16);
                i0 = static_cast<std::size_t>(w0 >> 16);
                const std::size_t spanSamples = static_cast<std::size_t>((w0 + spanQ) >> 16) - i0;
                if (spanSamples >= sample_count) {
                    i0 = 0u;
                    i1 = max_idx;
                } else {
                    i1 = i0 + spanSamples;
                }
            } else {
                const std::int64_t c0 = std::clamp<std::int64_t>(startQ16, 0, max_q16);
                const std::int64_t c1 = std::clamp<std::int64_t>(startQ16 + spanQ, 0, max_q16);
                i0 = static_cast<std::size_t>(c0 >> 16);
                i1 = std::max<std::size_t>(i0, static_cast<std::size_t>(c1 >> 16));
            }
            if (isDeepOwned && i1 > i0 && (i1 - i0) >= 8u) {
                return queryDeepCyclic(i0, i1);
            }
            std::int16_t lo = src_samples[wrapIdx(i0)], hi = lo;
            for (std::size_t k = i0 + 1u; k <= i1; ++k) {
                const std::int16_t v = src_samples[wrapIdx(k)];
                if (v < lo) lo = v;
                if (v > hi) hi = v;
            }
            return {lo, hi};
        };
        DeepMinMax cachedPairMm{0, 0};
        bool pairValid = false;
        for (std::size_t point = 0u; point < FREESCOPE_AMP_POINTS; ++point, pos_q16 += step_q16) {
            const std::int64_t binStartQ16 = pos_q16;
            const std::int64_t binEndQ16 = pos_q16 + (step_q16 > 0 ? step_q16 : 0);
            std::int32_t raw_q8 = 0;
            if (env_mode) {
                /* Persistent per-bin Envelope across ALL timebases (including step_q16 <= 65536). */
                if ((point & 1u) == 0u) {
                    const std::int64_t pairEndQ16 = binStartQ16 + (step_q16 > 0 ? step_q16 * 2 : 0);
                    if (!roll_cyclic && (pairEndQ16 < 0 || binStartQ16 > max_q16 + 65536)) {
                        pairValid = false;
                        dst16[point] = 0;
                        dst8[point] = 0;
                        continue;
                    }
                    const std::size_t pairIdx = point >> 1;
                    const DeepMinMax curMm = evalPairMinMax(binStartQ16, step_q16);
                    if (env_valid[ch][pairIdx] == 0u) {
                        env_lo[ch][pairIdx] = curMm.lo;
                        env_hi[ch][pairIdx] = curMm.hi;
                        env_valid[ch][pairIdx] = 1u;
                    } else if (model.isRunning()) {
                        if (curMm.lo < env_lo[ch][pairIdx]) env_lo[ch][pairIdx] = curMm.lo;
                        if (curMm.hi > env_hi[ch][pairIdx]) env_hi[ch][pairIdx] = curMm.hi;
                    }
                    cachedPairMm = {env_lo[ch][pairIdx], env_hi[ch][pairIdx]};
                    pairValid = true;
                    raw_q8 = cachedPairMm.lo;
                } else {
                    if (!pairValid) {
                        dst16[point] = 0;
                        dst8[point] = 0;
                        continue;
                    }
                    raw_q8 = cachedPairMm.hi;
                }
            } else {
                /* Intersect display bin with valid record [0, max_q16] unless cyclic Roll wraps continuously! */
                if (!roll_cyclic && (binEndQ16 < 0 || binStartQ16 > max_q16 + 65536)) {
                    if ((point & 1u) == 0u) pairValid = false;
                    dst16[point] = 0;
                    dst8[point] = 0;
                    continue;
                }
                const std::int64_t clampedQ16 = roll_cyclic
                    ? wrapQ16(binStartQ16) : std::clamp<std::int64_t>(binStartQ16, 0, max_q16);
                if (step_q16 <= 65536) {
                    raw_q8 = interpAt(clampedQ16, step_q16);
                } else if (peak_det) {
                    if ((point & 1u) == 0u) {
                        cachedPairMm = evalPairMinMax(binStartQ16, step_q16);
                        pairValid = true;
                        raw_q8 = cachedPairMm.lo;
                    } else {
                        if (!pairValid) {
                            dst16[point] = 0;
                            dst8[point] = 0;
                            continue;
                        }
                        raw_q8 = cachedPairMm.hi;
                    }
                } else {
                    std::size_t i0 = static_cast<std::size_t>(clampedQ16 >> 16);
                    std::size_t i1 = i0;
                    if (roll_cyclic) {
                        const std::size_t spanS = static_cast<std::size_t>((clampedQ16 + (step_q16 > 0 ? step_q16 : 0)) >> 16) - i0;
                        i1 = i0 + std::min<std::size_t>(spanS, max_idx);
                    } else {
                        const std::int64_t clampedEndQ16 = std::clamp<std::int64_t>(binEndQ16, 0, max_q16);
                        i1 = std::max<std::size_t>(i0, static_cast<std::size_t>(clampedEndQ16 >> 16));
                    }
                    if (i1 <= i0) {
                        raw_q8 = readSrc(i0);
                    } else if (high_res) {
                        /* High Res: consistent boxcar average across up to 8 filtered taps in [i0, i1]. */
                        std::int64_t sum = 0;
                        const std::size_t span = i1 - i0;
                        if (span <= 8u) {
                            for (std::size_t k = i0; k <= i1; ++k) sum += readSrc(k);
                            raw_q8 = static_cast<std::int32_t>(sum / static_cast<std::int64_t>(span + 1u));
                        } else {
                            for (std::size_t t = 0u; t < 8u; ++t) sum += readSrc(i0 + (span * t) / 7u);
                            raw_q8 = static_cast<std::int32_t>((sum + 4) >> 3);
                        }
                    } else {
                        /* Sample mode: exact center sample (preserves pulse levels without fake midpoints). */
                        raw_q8 = static_cast<std::int32_t>(src_samples[wrapIdx((i0 + i1) >> 1)]);
                    }
                }
            }
            std::int64_t s16 = (static_cast<std::int64_t>(raw_q8) * gain16_q16 + bias16_q16) >> 16;
            if (s16 < -32767) s16 = -32767;
            else if (s16 > 32767) s16 = 32767;
            std::int32_t out16 = static_cast<std::int32_t>(s16);
            if (avg_mode) {
                if (avg_eff <= 1u) {
                    avg_q8[ch][point] = out16 * 256;
                } else if (avg_new_capture && model.isRunning()) {
                    avg_q8[ch][point] += (out16 * 256 - avg_q8[ch][point]) / static_cast<std::int32_t>(avg_eff);
                }
                out16 = (avg_q8[ch][point] + 128) >> 8;
            }
            dst16[point] = static_cast<std::int16_t>(out16);
            int s8 = (out16 >= 0) ? ((out16 + 100) / 200) : ((out16 - 100) / 200);
            if (s8 < -128) s8 = -128;
            else if (s8 > 127) s8 = 127;
            dst8[point] = static_cast<std::int8_t>(s8);
        }
        /* When Zoom is active, slice FREESCOPE_AMP_ZOOM_POINTS directly from the raw DDR3 capture
           for [zoomScreenTime(0), zoomScreenTime(1)] with cyclic Roll AND persistent Envelope parity! */
        if (model.zoomState().active) {
            const double zFirstTime = model.zoomScreenTime(0.0);
            const double zSpan = model.zoomScreenTime(1.0) - zFirstTime;
            const double zFirstPos = (captureView.triggerTimeSeconds + zFirstTime) * source.sampleRateHz -
                                     static_cast<double>(source.firstSample);
            const double zStepPos = (zSpan > 0.0 ? zSpan : time_span) * source.sampleRateHz /
                                    static_cast<double>(FREESCOPE_AMP_ZOOM_POINTS - 1u);
            std::int64_t zPosQ16 = static_cast<std::int64_t>(std::llround(zFirstPos * 65536.0));
            const std::int64_t zStepQ16 = static_cast<std::int64_t>(std::llround(zStepPos * 65536.0));
            DeepMinMax zPairMm{0, 0};
            bool zPairValid = false;
            for (std::size_t zp = 0u; zp < FREESCOPE_AMP_ZOOM_POINTS; ++zp, zPosQ16 += zStepQ16) {
                const std::int64_t zEndQ16 = zPosQ16 + (zStepQ16 > 0 ? zStepQ16 : 0);
                std::int32_t zRaw = 0;
                if (env_mode) {
                    if ((zp & 1u) == 0u) {
                        const std::int64_t zPairEndQ16 = zPosQ16 + (zStepQ16 > 0 ? zStepQ16 * 2 : 0);
                        if (!roll_cyclic && (zPairEndQ16 < 0 || zPosQ16 > max_q16 + 65536)) {
                            zPairValid = false;
                            wave.zoom_samples16[ch][zp] = 0;
                            continue;
                        }
                        const std::size_t zPairIdx = zp >> 1;
                        const DeepMinMax curMm = evalPairMinMax(zPosQ16, zStepQ16);
                        if (z_env_valid[ch][zPairIdx] == 0u) {
                            z_env_lo[ch][zPairIdx] = curMm.lo;
                            z_env_hi[ch][zPairIdx] = curMm.hi;
                            z_env_valid[ch][zPairIdx] = 1u;
                        } else if (model.isRunning()) {
                            if (curMm.lo < z_env_lo[ch][zPairIdx]) z_env_lo[ch][zPairIdx] = curMm.lo;
                            if (curMm.hi > z_env_hi[ch][zPairIdx]) z_env_hi[ch][zPairIdx] = curMm.hi;
                        }
                        zPairMm = {z_env_lo[ch][zPairIdx], z_env_hi[ch][zPairIdx]};
                        zPairValid = true;
                        zRaw = zPairMm.lo;
                    } else {
                        if (!zPairValid) {
                            wave.zoom_samples16[ch][zp] = 0;
                            continue;
                        }
                        zRaw = zPairMm.hi;
                    }
                } else {
                    if (!roll_cyclic && (zEndQ16 < 0 || zPosQ16 > max_q16 + 65536)) {
                        if ((zp & 1u) == 0u) zPairValid = false;
                        wave.zoom_samples16[ch][zp] = 0;
                        continue;
                    }
                    const std::int64_t zClamped = roll_cyclic
                        ? wrapQ16(zPosQ16) : std::clamp<std::int64_t>(zPosQ16, 0, max_q16);
                    if (zStepQ16 <= 65536) {
                        zRaw = interpAt(zClamped, zStepQ16);
                    } else if (peak_det || isDeepOwned) {
                        if ((zp & 1u) == 0u) {
                            zPairMm = evalPairMinMax(zPosQ16, zStepQ16);
                            zPairValid = true;
                            zRaw = zPairMm.lo;
                        } else {
                            if (!zPairValid) {
                                wave.zoom_samples16[ch][zp] = 0;
                                continue;
                            }
                            zRaw = zPairMm.hi;
                        }
                    } else {
                        std::size_t i0 = static_cast<std::size_t>(zClamped >> 16);
                        std::size_t i1 = i0;
                        if (roll_cyclic) {
                            const std::size_t spanS = static_cast<std::size_t>((zClamped + (zStepQ16 > 0 ? zStepQ16 : 0)) >> 16) - i0;
                            i1 = i0 + std::min<std::size_t>(spanS, max_idx);
                        } else {
                            i1 = std::min<std::size_t>(max_idx, static_cast<std::size_t>(std::clamp<std::int64_t>(zEndQ16, 0, max_q16) >> 16));
                        }
                        zRaw = static_cast<std::int32_t>(src_samples[wrapIdx((i0 + i1) >> 1)]);
                    }
                }
                std::int64_t zs16 = (static_cast<std::int64_t>(zRaw) * gain16_q16 + bias16_q16) >> 16;
                wave.zoom_samples16[ch][zp] = static_cast<std::int16_t>(std::clamp<std::int64_t>(zs16, -32767, 32767));
            }
        }
    }
    if (avg_new_capture) {
        avg_last_wave_rev = captureView.revision;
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
    const auto& disp = model.displaySettings();
    std::snprintf(wave.state_json, sizeof(wave.state_json),
        "{\"tb_ns\":%lu,\"acq\":\"%s\",\"trig_src\":%u,\"trig_edge\":\"%s\",\"trig_mv\":%ld,\"model_revision\":%lu,"
        "\"pane_count\":%u,\"panes\":[%lu,%lu,%lu,%lu],\"cursor\":%u,\"menu\":%u,\"zoom\":%u,\"meas_on\":%u,\"sel\":%u,"
        "\"arr\":\"%s\",\"curx\":[%u,%u],\"pers\":%u,\"style\":%u,\"int\":%d,\"pgen\":%lu,\"ch\":["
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
        static_cast<unsigned>(disp.persistence), static_cast<unsigned>(disp.traceStyle),
        disp.intensity, static_cast<unsigned long>(model.persistenceGeneration()),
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

    /* CPU0-unified FFT spectrum publication (~12 Hz or immediate on model revision change). */
    const bool specActive = model.spectrumEnabled() ||
                            (model.mathEnabled() && model.mathOperation() == MathOperation::Fft);
    static bool lastSpecActive = false;
    static std::uint32_t lastSpecUs = 0u;
    static std::uint32_t lastSpecModelRev = 0u;
    static std::uint32_t specSeq = 0u;
    static SpectrumAnalysisResult specRes{};
    static FreescopeAmpSpectrum ampSpec{};
    if (specActive) {
        const bool due = !lastSpecActive ||
                         lastSpecModelRev != wave.model_revision ||
                         static_cast<std::uint32_t>(timestampUs - lastSpecUs) >= 80000u;
        if (due && calculateSpectrumAnalysis(model, specRes) && specRes.valid) {
            std::memset(&ampSpec, 0, sizeof(ampSpec));
            ampSpec.magic = FREESCOPE_SPEC_MAGIC;
            ampSpec.seq = ++specSeq;
            ampSpec.fft_size = static_cast<std::uint32_t>(specRes.fftSize);
            ampSpec.bin_count = static_cast<std::uint16_t>(
                std::min<std::size_t>(specRes.displayCount, FREESCOPE_AMP_SPEC_BINS));
            ampSpec.source_ch = static_cast<std::uint8_t>(specRes.sourceChannel);
            ampSpec.window = static_cast<std::uint8_t>(model.spectrumWindow());
            ampSpec.avg_mode = static_cast<std::uint8_t>(model.spectrumAvgMode());
            ampSpec.peak_count = static_cast<std::uint8_t>(
                std::min<std::size_t>(specRes.peakCount, FREESCOPE_AMP_SPEC_PEAKS));
            ampSpec.metrics_valid = specRes.metricsValid ? 1u : 0u;
            ampSpec.active = 1u;
            ampSpec.rbw_hz = static_cast<float>(specRes.rbwHz);
            ampSpec.max_shown_hz = static_cast<float>(specRes.maxShownHz);
            ampSpec.fund_hz = static_cast<float>(specRes.fundHz);
            ampSpec.fund_dbv = static_cast<float>(specRes.fundDbv);
            ampSpec.thd_db = static_cast<float>(specRes.thdDb);
            ampSpec.thd_pct = static_cast<float>(specRes.thdPct);
            ampSpec.snr_db = static_cast<float>(specRes.snrDb);
            ampSpec.sinad_db = static_cast<float>(specRes.sinadDb);
            ampSpec.sfdr_db = static_cast<float>(specRes.sfdrDb);
            ampSpec.enob = static_cast<float>(specRes.enob);
            for (std::size_t p = 0u; p < ampSpec.peak_count; ++p) {
                ampSpec.peaks[p].freq_hz = static_cast<float>(specRes.peaks[p].frequencyHz);
                ampSpec.peaks[p].dbv = static_cast<float>(specRes.peaks[p].dbv);
                ampSpec.peaks[p].harmonic = specRes.peaks[p].harmonicOrder;
            }
            for (std::size_t i = 0u; i < ampSpec.bin_count; ++i) {
                const float cdb = std::clamp(specRes.displayDbv[i] * 100.0f, -15000.0f, 4000.0f);
                ampSpec.bins_cdbv[i] = static_cast<std::int16_t>(std::lround(cdb));
            }
            (void)freescope_amp_spec_publish(ipc, &ampSpec);
            lastSpecUs = timestampUs;
            lastSpecModelRev = wave.model_revision;
            lastSpecActive = true;
        }
    } else if (lastSpecActive) {
        std::memset(&ampSpec, 0, sizeof(ampSpec));
        ampSpec.magic = FREESCOPE_SPEC_MAGIC;
        ampSpec.seq = ++specSeq;
        ampSpec.active = 0u;
        (void)freescope_amp_spec_publish(ipc, &ampSpec);
        lastSpecActive = false;
    }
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
    stm32_link.init(nullptr); /* Safe volatile stub until STM32 physical SPI/I2C pins are finalized */
    stm32_link.setSingleShotHook(
        [](bool armed, void*) {
            single_shot_armed = armed;
            if (armed) {
                single_armed_rev = deepMemoryPool().revision();
                deep_config_dirty = true;
            }
        },
        nullptr);
    (void)stm32_link.syncFrontend(model);
    ipc->cpu0_ready = FREESCOPE_AMP_CPU0_READY;
    ocm_status->active_sctlr = readSctlr();
    ocm_status->active_actlr = readActlr();
    ocm_status->active_scu_ctrl = readRegister(0xF8F00000u);
    ocm_status->active_l2_ctrl = readRegister(0xF8F02100u);
    publishOcmTelemetry(1u);
    __asm__ volatile("dsb sy" ::: "memory");
    std::uint32_t clock_frames = 0u;
    std::uint64_t last_publish_cycles = 0u;
    std::uint64_t last_ui_cycles = 0u;
    std::uint64_t last_bus_tick_cycles = 0u;
    std::uint64_t last_bus_tick_revision = model.revision();
    std::uint64_t last_published_rev = ~std::uint64_t{0};
    const std::uint64_t publish_interval_cycles = freescope_timer_hz() / 100u; /* 100 Hz max IPC wave push (>60 Hz WS) */
    const std::uint64_t ui_refresh_cycles = freescope_timer_hz() / 3u;         /* 3 Hz live measurement/clock UI sync */
    const std::uint64_t bus_refresh_cycles = freescope_timer_hz() / 10u;      /* 10 Hz live bus decode and UI sync */
    for (;;) {
        beginAllocationTracking();
        FreescopeAmpCommand command{};
        while (freescope_amp_command_pop(ipc, &command)) {
            char response[128] = "ERR invalid command\n";
            if (applyCommand(command.cmd, response, sizeof(response))) {
                if (std::strncmp(response, "ERR invalid command", 19u) == 0) {
                    std::snprintf(response, sizeof(response), "OK\n");
                }
            }
            /* Never block SCPI or mutate a stopped capture: flag deep re-arm if config changed. */
            if (model.targetRecordLength() != deep_last_depth ||
                std::fabs(model.secondsPerDivision() - deep_last_tb) > model.secondsPerDivision() * 1e-6) {
                deep_config_dirty = true;
            }
            /* Publish updated ScopeModel state + full UI view-model before acknowledging (< 1 ms!). */
            const std::uint64_t now_cmd = freescope_timer_cycles();
            publishWave(static_cast<std::uint32_t>(now_cmd * 1000000u / freescope_timer_hz()));
            publishUi();
            last_publish_cycles = now_cmd;
            last_ui_cycles = now_cmd;
            last_published_rev = model.revision();
            freescope_amp_set_response(ipc, command.seq, response);
        }
        (void)stm32_link.pollEvents(model);
        (void)stm32_link.syncFrontend(model);
        const std::uint64_t start = freescope_timer_cycles();
        const bool newlyCommitted = stepAcquisition(start);
        updateRollOffset(static_cast<std::uint32_t>(start * 1000000u / freescope_timer_hz()));
        if (model.busSearchActive() ||
            (model.busConfig().enabled && (model.revision() != last_bus_tick_revision ||
                                          start - last_bus_tick_cycles >= bus_refresh_cycles))) {
            model.tickBus();
            last_bus_tick_cycles = start;
            last_bus_tick_revision = model.revision();
        }
        if (newlyCommitted && !model.busConfig().enabled) {
            publishUi();
            last_ui_cycles = start;
        }
        advanceTicks(1u);
        refreshFrame();
        const std::uint64_t mid = freescope_timer_cycles();
        const bool revChanged = model.revision() != last_published_rev;
        if (revChanged || (mid - last_publish_cycles) >= publish_interval_cycles) {
            publishWave(static_cast<std::uint32_t>(mid * 1000000u / freescope_timer_hz()));
            last_publish_cycles = mid;
        }
        const bool busEnabled = model.busConfig().enabled;
        const auto ui_interval = busEnabled ? bus_refresh_cycles : ui_refresh_cycles;
        if (revChanged || ((mid - last_ui_cycles) >= ui_interval &&
                           (busEnabled || model.resultTableVisible() || model.xyMode() ||
                            (model.menuOpen() && model.page() == MenuPage::Measurement)))) {
            publishUi();
            last_ui_cycles = mid;
            last_published_rev = model.revision();
        }
        endAllocationTracking();
        const std::uint64_t end = freescope_timer_cycles();
        const std::uint32_t elapsed = static_cast<std::uint32_t>((end - start) * 1000000u / freescope_timer_hz());
        model.tickToast(static_cast<double>(elapsed) * 1.0e-6);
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
    (void)deepMemoryPool().attach(
        reinterpret_cast<DeepMemoryStorage*>(kDeepMemoryBankA),
        reinterpret_cast<DeepMemoryStorage*>(kDeepMemoryBankB));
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
    lv_indev_t* touch_indev = lv_indev_create();
    if (touch_indev != nullptr) {
        lv_indev_set_type(touch_indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(touch_indev, [](lv_indev_t*, lv_indev_data_t* data) {
            freescope::amp::Stm32TouchSnapshot t{};
            if (!stm32_link.popTouch(t)) {
                t = stm32_link.touch();
            }
            data->point.x = static_cast<std::int32_t>(t.x);
            data->point.y = static_cast<std::int32_t>(t.y);
            data->state = t.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
            data->continue_reading = stm32_link.touchPendingCount() > 0u;
        });
    }
    model.dispatch(UiAction::ToggleChannel, 3);
    model.dispatch(UiAction::SelectChannel, 0);
    for (std::size_t ch = 0u; ch < 4u; ++ch) (void)model.setChannelVoltsPerDivision(ch, 0.2);
    (void)model.setTimebaseSecondsPerDivision(1.0e-6);
    model.setFixedClock(2026, 12, 1, 12, 0, 0);
    (void)model.ingestExternalCapture(captureSlot(0u).view);
    view = new ScopeView(model, group, []() -> std::uint32_t {
        // CPU0 advances the LVGL clock once per frame.
        return static_cast<std::uint32_t>(freescope_timer_cycles() / (FREESCOPE_GLOBAL_TIMER_HZ / 1000u));
    });
    view->setDirectWaveformMode(true);
    view->build();
    renderer.reset();
    refreshFrame();
    std::memset(reinterpret_cast<void*>(0x0F000000u), 0, sizeof(FreescopeAmpIpc));
    ipc->magic = FREESCOPE_AMP_MAGIC;
    ipc->version = FREESCOPE_AMP_VERSION;
    publishWave(0u);
    publishUi();
    if (xTaskCreate(scopeUiTask, "ScopeUI", 32768u, nullptr, tskIDLE_PRIORITY + 2u, nullptr) != pdPASS)
        for (;;) __asm__ volatile("wfi");
    vPortInstallFreeRTOSVectorTable();
    vTaskStartScheduler();
    return 1;
}
