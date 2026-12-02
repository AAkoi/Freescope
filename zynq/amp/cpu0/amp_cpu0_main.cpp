#include "amp_ipc.h"
#include "capture_pipeline.hpp"
#include "c4_port.hpp"
#include "core_fft.hpp"
#include "deep_memory.hpp"
#include "rgb565_waveform.hpp"
#include "scope_model.hpp"
#include "scope_view.hpp"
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
std::uint64_t deep_revision = 1000u;
std::uint32_t deep_tick_counter = 0u;
StaticTask_t idle_tcb;

const ExternalCaptureView& activeCaptureView()
{
    if (deep_mode_active && deepMemoryPool().attached() && deepMemoryPool().activeSampleCount() >= 2u) {
        return deepMemoryPool().captureView();
    }
    return captureSlot(capture_index).view;
}

bool wantDeepCaptureForCurrentSettings()
{
    const std::size_t targetDepth = model.targetRecordLength();
    const double tb = model.secondsPerDivision();
    const double shallowSpan = static_cast<double>(kCapturePoints) / 250.0e6;
    return deepMemoryPool().attached() && ((targetDepth > kCapturePoints) || (10.0 * tb > shallowSpan));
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
    const bool wantDeep = wantDeepCaptureForCurrentSettings();
    if (!wantDeep) {
        if (deepMemoryPool().captureInProgress()) {
            deepMemoryPool().cancelStaging();
        }
        deep_mode_active = false;
        deep_config_dirty = false;
        deep_last_depth = targetDepth;
        deep_last_tb = tb;
        ++capture_index;
        (void)model.ingestExternalCapture(captureSlot(capture_index).view);
        if (single_shot_armed) {
            single_shot_armed = false;
            if (model.isRunning()) model.dispatch(UiAction::RunStop);
        }
        return true;
    }

    const bool cfgChanged = deep_config_dirty ||
                            (targetDepth != deep_last_depth) ||
                            (std::fabs(tb - deep_last_tb) > tb * 1e-6);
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
        const double acqClockSec = static_cast<double>(nowCycles) / static_cast<double>(freescope_timer_hz());
        if (!deepMemoryPool().beginChunkedCapture(
                targetDepth, tb, ++deep_revision, model.triggerLevelVolts(),
                model.triggerRisingEdge(), model.triggerSource(), acqClockSec,
                model.captureMode())) {
            return false;
        }
    }

    /* Bounded ~65k-sample chunk per UI tick (~6-8 ms on Cortex-A9): keeps UI 55-65+ FPS and
       SCPI < 25 ms even during 4-channel 10 Mpts DDR3 captures! */
    constexpr std::size_t kChunkSamples = 65536u;
    if (deepMemoryPool().stepChunkedCapture(kChunkSamples)) {
        deep_mode_active = true;
        (void)model.ingestExternalCapture(deepMemoryPool().captureView());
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
 * Phase C optimizations:
 *  - Channel-batched L1 column-major bit-planes (1 channel = 32 KiB stays 100% L1 D-cache resident!)
 *  - Branchless int8 -> [0..255] mapping (zero clamp branches, zero dirty-table RMWs in hot loop)
 *  - 32x32 L1-tiled DDR composite (2 KiB tile stays L1-hot, eliminates 4.3 KiB stride thrash)
 *    + per-row exact dirty-range cache clean
 *  - True 4-level bit-sliced Digital Phosphor (DPO) accumulation (5 bitwise ops / 32 pixels)
 *    + 2-instruction 32-pixel parallel frame decay + 4-level hot-core RGB565 LUT. */
void runWavesBench(char* response, std::size_t capacity)
{
    static std::int8_t adc_buf[4][2048] __attribute__((aligned(32)));
    static std::uint32_t cur_plane[4][1024][8] __attribute__((aligned(32)));
    static std::uint32_t prev_plane[4][1024][8] __attribute__((aligned(32)));
    static std::uint32_t dpo_hi[4][1024][8] __attribute__((aligned(32)));
    static std::uint16_t trig_offs[512] __attribute__((aligned(32)));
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

    auto plotDpoBitSpan = [](std::uint32_t loPlane[8], std::uint32_t hiPlane[8],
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

    auto benchAccum = [&](std::size_t numCh, std::size_t pts, int wavesPerFrame,
                          bool dpoMode, bool overlayPane,
                          std::uint32_t& outPerWaveNs, std::uint32_t& outWfms60Hz,
                          std::uint32_t& outOhUs) {
        constexpr int paneY0 = 120;
        const std::uint16_t lut[4][4] = {
            {0x0000u, 0x6300u, 0xFFE0u, 0xFFF2u},
            {0x0000u, 0x1321u, 0x3786u, 0xBFDAu},
            {0x0000u, 0x6180u, 0xFB40u, 0xFDB2u},
            {0x0000u, 0x3258u, 0x8CBFu, 0xDF1Fu},
        };
        const std::size_t xStep = pts <= 256u ? 4u : 1u;
        const std::size_t paneWidthPx = pts * xStep;
        for (std::size_t ch = 0u; ch < numCh; ++ch) {
            std::memset(cur_plane[ch], 0, pts * 32u);
            std::memset(prev_plane[ch], 0, pts * 32u);
            if (dpoMode) std::memset(dpo_hi[ch], 0, pts * 32u);
        }

        /* A) L1-tiled channel-batched accumulation:
         *    Monochrome: 1024 cols x 32 B = 32 KiB (fits 100% in Cortex-A9 32 KiB L1 D-cache).
         *    4-level DPO: split into 512-col halves so (lo + hi) = 512 x 64 B = 32 KiB stays 100% L1-hot! */
        const std::uint64_t w0 = freescope_timer_cycles();
        for (int w = 0; w < wavesPerFrame; ++w) {
            const int off = neonFindRisingTrigger(adc_buf[0] + (w & 63), pts, -2, 2);
            trig_offs[w] = static_cast<std::uint16_t>(off > 0 ? (static_cast<unsigned>(off) & 255u) : 0u);
        }
        const std::size_t chunkPts = dpoMode ? std::min<std::size_t>(pts, 512u) : pts;
        for (std::size_t ch = 0u; ch < numCh; ++ch) {
            std::uint32_t (*__restrict__ pl)[8] = cur_plane[ch];
            std::uint32_t (*__restrict__ hiPl)[8] = dpo_hi[ch];
            const std::int8_t* const chBuf = adc_buf[ch];
            for (std::size_t pStart = 0u; pStart < pts; pStart += chunkPts) {
                const std::size_t pEnd = std::min<std::size_t>(pts, pStart + chunkPts);
                for (int w = 0; w < wavesPerFrame; ++w) {
                    const std::int8_t* __restrict__ s = chBuf + trig_offs[w];
                    unsigned prevY = static_cast<unsigned>(127 - static_cast<int>(s[pStart > 0u ? pStart - 1u : 0u]));
                    if (!dpoMode) {
                        for (std::size_t p = pStart; p < pEnd; ++p) {
                            const unsigned y = static_cast<unsigned>(127 - static_cast<int>(s[p]));
                            const unsigned lo = y < prevY ? y : prevY;
                            const unsigned hi = y > prevY ? y : prevY;
                            plotColumnBitSpan(pl[p], lo, hi);
                            prevY = y;
                        }
                    } else {
                        for (std::size_t p = pStart; p < pEnd; ++p) {
                            const unsigned y = static_cast<unsigned>(127 - static_cast<int>(s[p]));
                            const unsigned lo = y < prevY ? y : prevY;
                            const unsigned hi = y > prevY ? y : prevY;
                            plotDpoBitSpan(pl[p], hiPl[p], lo, hi);
                            prevY = y;
                        }
                    }
                }
            }
        }
        const std::uint64_t w1 = freescope_timer_cycles();
        const std::uint64_t wave_total_ns = (w1 - w0) * 1000000000ULL / hz;
        outPerWaveNs = static_cast<std::uint32_t>(wave_total_ns / static_cast<std::uint64_t>(wavesPerFrame));

        /* B) 32x32 L1-tiled 60 Hz DDR composite + coalesced exact dirty-row cache clean + decay/clear */
        const std::uint64_t oh0 = freescope_timer_cycles();
        std::uint32_t overlayDirtyBands[8]{};
        for (std::size_t ch = 0u; ch < numCh; ++ch) {
            const int px0 = overlayPane ? 74 : ((ch & 1u) ? (74 + static_cast<int>(paneWidthPx)) : 74);
            const int py0 = overlayPane ? paneY0 : (paneY0 + ((ch >> 1u) ? 420 : 0));
            const std::uint16_t color = lut[ch][2];
            std::uint32_t (*__restrict__ curPl)[8] = cur_plane[ch];
            std::uint32_t (*__restrict__ prevPl)[8] = prev_plane[ch];
            std::uint32_t (*__restrict__ hiPl)[8] = dpo_hi[ch];
            FreescopeCacheRange ranges[256];
            std::size_t rangeCount = 0u;
            for (unsigned word = 0u; word < 8u; ++word) {
                std::uint32_t bandAny = 0u;
                for (std::size_t p = 0u; p < pts; ++p) {
                    bandAny |= dpoMode ? (curPl[p][word] | hiPl[p][word])
                                       : (curPl[p][word] | prevPl[p][word]);
                }
                if (bandAny == 0u) continue;
                const int bandY = py0 + static_cast<int>(word * 32u);
                for (std::size_t tile = 0u; tile < pts; tile += 32u) {
                    const std::size_t tileEnd = std::min<std::size_t>(pts, tile + 32u);
                    for (std::size_t p = tile; p < tileEnd; ++p) {
                        const int x = px0 + static_cast<int>(p * xStep);
                        if (!dpoMode) {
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
                            std::uint32_t draw = cur;
                            while (draw != 0u) {
                                const unsigned bit = static_cast<unsigned>(__builtin_ctz(draw));
                                draw &= (draw - 1u);
                                const std::size_t idx = static_cast<std::size_t>(bandY + static_cast<int>(bit)) * kWidth + static_cast<std::size_t>(x);
                                framebuffer[idx] = color;
                            }
                            prevPl[p][word] = cur;
                            curPl[p][word] = 0u;
                        } else {
                            const std::uint32_t loW = curPl[p][word];
                            const std::uint32_t hiW = hiPl[p][word];
                            std::uint32_t any = loW | hiW;
                            if (any == 0u) continue;
                            while (any != 0u) {
                                const unsigned bit = static_cast<unsigned>(__builtin_ctz(any));
                                any &= (any - 1u);
                                const unsigned lvl = ((hiW >> bit) & 1u) * 2u + ((loW >> bit) & 1u);
                                const std::size_t idx = static_cast<std::size_t>(bandY + static_cast<int>(bit)) * kWidth + static_cast<std::size_t>(x);
                                framebuffer[idx] = lut[ch][lvl];
                            }
                            hiPl[p][word] = hiW & loW;
                            curPl[p][word] = hiW ^ loW;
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
    std::uint32_t ns4_dpo = 0u, wfms4_dpo = 0u, oh4_dpo = 0u;
    benchAccum(1u, 256u, 512, false, true, ns1_256, wfms1_256, oh1_256);
    benchAccum(1u, 1024u, 256, false, true, ns1_1024, wfms1_1024, oh1_1024);
    benchAccum(4u, 512u, 128, false, false, ns4_512, wfms4_512, oh4_512);
    benchAccum(4u, 1024u, 128, false, true, ns4_1024, wfms4_1024, oh4_1024);
    benchAccum(4u, 1024u, 128, true, true, ns4_dpo, wfms4_dpo, oh4_dpo);

    /* Restore clean UI framebuffer */
    last_ui_revision = ~std::uint64_t{0};
    refreshFrame();
    std::snprintf(response, capacity,
        "OK t=%lu w1_256=%lu w1k=%lu w4_512=%lu w4k=%lu dpo4=%lu oh=%lu/%lu/%lu\n",
        static_cast<unsigned long>(trig_ns),
        static_cast<unsigned long>(wfms1_256),
        static_cast<unsigned long>(wfms1_1024),
        static_cast<unsigned long>(wfms4_512),
        static_cast<unsigned long>(wfms4_1024),
        static_cast<unsigned long>(wfms4_dpo),
        static_cast<unsigned long>(oh4_512),
        static_cast<unsigned long>(oh4_1024),
        static_cast<unsigned long>(oh4_dpo));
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
        command[consumed] == '\0' && channel < 10u) {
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
    const std::size_t len = freescope::amp::buildUiJson(model, ui_buf, sizeof(ui_buf));
    if (len > 0u) {
        (void)freescope_amp_ui_publish(ipc, ui_buf, len);
    }
}

void publishWave(std::uint32_t timestampUs)
{
    FreescopeAmpWaveSlot wave{};
    const ExternalCaptureView& captureView = activeCaptureView();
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
    wave.meas_enabled = model.resultTable().visible ? 1u : 0u;
    wave.point_count = FREESCOPE_AMP_POINTS;
    const double first_time = model.screenTime(0.0);
    const double time_span = model.screenTime(1.0) - first_time;
    static constexpr double kProbeMults[4] = {1.0, 10.0, 100.0, 1000.0};
    static constexpr unsigned kProbeInts[4] = {1u, 10u, 100u, 1000u};
    std::uint8_t enabled_count = 0u;
    static std::int32_t avg_q8[4][FREESCOPE_AMP_POINTS]{};
    static std::uint32_t avg_count = 0u;
    static std::uint64_t avg_last_rev = ~std::uint64_t{0};
    static std::uint64_t avg_last_wave_rev = ~std::uint64_t{0};
    const AcquisitionMode acq_mode = model.acquisitionMode();
    const bool high_res = (acq_mode == AcquisitionMode::HighRes);
    const bool peak_det = (acq_mode == AcquisitionMode::PeakDetect);
    const bool avg_mode = (acq_mode == AcquisitionMode::Average);
    if (!avg_mode || model.revision() != avg_last_rev) {
        avg_count = 0u;
        avg_last_rev = model.revision();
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
        /* Full-precision Q16 affine + linear interpolation / HighRes / PeakDetect / Average:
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
        const std::size_t max_idx = source.sampleCount - 1u;
        const std::int64_t max_q16 = static_cast<std::int64_t>(max_idx) << 16;
        const std::int16_t* __restrict__ src_samples = source.samples;
        std::int16_t* __restrict__ dst16 = wave.samples16[ch];
        std::int8_t* __restrict__ dst8 = wave.samples[ch];
        auto readSrc = [&](std::size_t idx) -> std::int32_t {
            if (!high_res || idx < 4u || idx + 4u > max_idx) {
                return static_cast<std::int32_t>(src_samples[idx]);
            }
            /* 9-tap zero-phase Gaussian/binomial low-pass filter for High Res mode. */
            return (static_cast<std::int32_t>(src_samples[idx - 4u]) +
                    static_cast<std::int32_t>(src_samples[idx - 3u]) * 8 +
                    static_cast<std::int32_t>(src_samples[idx - 2u]) * 28 +
                    static_cast<std::int32_t>(src_samples[idx - 1u]) * 56 +
                    static_cast<std::int32_t>(src_samples[idx]) * 70 +
                    static_cast<std::int32_t>(src_samples[idx + 1u]) * 56 +
                    static_cast<std::int32_t>(src_samples[idx + 2u]) * 28 +
                    static_cast<std::int32_t>(src_samples[idx + 3u]) * 8 +
                    static_cast<std::int32_t>(src_samples[idx + 4u]) + 128) >> 8;
        };
        const bool isDeepOwned = deepMemoryPool().ownsChannelPointer(ch, src_samples);
        DeepMinMax cachedPairMm{0, 0};
        for (std::size_t point = 0u; point < FREESCOPE_AMP_POINTS; ++point, pos_q16 += step_q16) {
            const std::int64_t binStartQ16 = pos_q16;
            const std::int64_t binEndQ16 = pos_q16 + (step_q16 > 0 ? step_q16 : 0);
            /* Intersect display bin with valid record [0, max_q16] — no false zero at right edge! */
            if (binEndQ16 < 0 || binStartQ16 > max_q16 + 65536) {
                dst16[point] = 0;
                dst8[point] = 0;
                continue;
            }
            const std::int64_t clampedQ16 = std::clamp<std::int64_t>(binStartQ16, 0, max_q16);
            std::int32_t raw_q8 = 0;
            if (step_q16 <= 65536) {
                /* Zoomed-in or 1:1: 64-bit safe Q16 linear interpolation eliminates stairsteps & overflow. */
                const std::size_t i0 = static_cast<std::size_t>(clampedQ16 >> 16);
                const std::size_t i1 = i0 < max_idx ? (i0 + 1u) : max_idx;
                const std::int64_t frac = static_cast<std::int64_t>(clampedQ16 & 0xFFFF);
                const std::int64_t v0 = readSrc(i0);
                const std::int64_t v1 = readSrc(i1);
                raw_q8 = static_cast<std::int32_t>(v0 + (((v1 - v0) * frac) >> 16));
            } else if (peak_det) {
                /* 512 paired [lo, hi] bins: mathematically impossible to drop any 1-sample glitch at any pan! */
                if ((point & 1u) == 0u) {
                    const std::int64_t pairEndQ16 = std::min<std::int64_t>(max_q16, binStartQ16 + step_q16 * 2);
                    const std::size_t i0 = static_cast<std::size_t>(clampedQ16 >> 16);
                    const std::size_t i1 = pairEndQ16 > 0
                        ? std::min<std::size_t>(max_idx, static_cast<std::size_t>(pairEndQ16 >> 16)) : i0;
                    if (isDeepOwned && i1 > i0 && (i1 - i0) >= 8u) {
                        cachedPairMm = deepMemoryPool().queryMinMax(ch, i0, i1);
                    } else {
                        std::int16_t lo = src_samples[i0], hi = lo;
                        for (std::size_t k = i0 + 1u; k <= i1; ++k) {
                            const std::int16_t v = src_samples[k];
                            if (v < lo) lo = v;
                            if (v > hi) hi = v;
                        }
                        cachedPairMm = {lo, hi};
                    }
                    raw_q8 = cachedPairMm.lo;
                } else {
                    raw_q8 = cachedPairMm.hi;
                }
            } else {
                const std::size_t i0 = static_cast<std::size_t>(clampedQ16 >> 16);
                const std::int64_t clampedEndQ16 = std::clamp<std::int64_t>(binEndQ16, 0, max_q16);
                const std::size_t i1 = std::max<std::size_t>(i0, static_cast<std::size_t>(clampedEndQ16 >> 16));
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
                    raw_q8 = static_cast<std::int32_t>(src_samples[(i0 + i1) >> 1]);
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
           for [zoomScreenTime(0), zoomScreenTime(1)] so Web Zoom recovers full raw resolution! */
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
            for (std::size_t zp = 0u; zp < FREESCOPE_AMP_ZOOM_POINTS; ++zp, zPosQ16 += zStepQ16) {
                const std::int64_t zEndQ16 = zPosQ16 + (zStepQ16 > 0 ? zStepQ16 : 0);
                if (zEndQ16 < 0 || zPosQ16 > max_q16 + 65536) {
                    wave.zoom_samples16[ch][zp] = 0;
                    continue;
                }
                const std::int64_t zClamped = std::clamp<std::int64_t>(zPosQ16, 0, max_q16);
                std::int32_t zRaw = 0;
                if (zStepQ16 <= 65536) {
                    const std::size_t i0 = static_cast<std::size_t>(zClamped >> 16);
                    const std::size_t i1 = i0 < max_idx ? (i0 + 1u) : max_idx;
                    const std::int64_t frac = static_cast<std::int64_t>(zClamped & 0xFFFF);
                    const std::int64_t v0 = readSrc(i0);
                    const std::int64_t v1 = readSrc(i1);
                    zRaw = static_cast<std::int32_t>(v0 + (((v1 - v0) * frac) >> 16));
                } else if (peak_det || isDeepOwned) {
                    if ((zp & 1u) == 0u) {
                        const std::int64_t pe = std::min<std::int64_t>(max_q16, zPosQ16 + zStepQ16 * 2);
                        const std::size_t i0 = static_cast<std::size_t>(zClamped >> 16);
                        const std::size_t i1 = pe > 0 ? std::min<std::size_t>(max_idx, static_cast<std::size_t>(pe >> 16)) : i0;
                        if (isDeepOwned && i1 > i0 && (i1 - i0) >= 8u) {
                            zPairMm = deepMemoryPool().queryMinMax(ch, i0, i1);
                        } else {
                            std::int16_t lo = src_samples[i0], hi = lo;
                            for (std::size_t k = i0 + 1u; k <= i1; ++k) {
                                const std::int16_t v = src_samples[k];
                                if (v < lo) lo = v;
                                if (v > hi) hi = v;
                            }
                            zPairMm = {lo, hi};
                        }
                        zRaw = zPairMm.lo;
                    } else {
                        zRaw = zPairMm.hi;
                    }
                } else {
                    const std::size_t i0 = static_cast<std::size_t>(zClamped >> 16);
                    const std::size_t i1 = std::min<std::size_t>(max_idx, static_cast<std::size_t>(std::clamp<std::int64_t>(zEndQ16, 0, max_q16) >> 16));
                    zRaw = static_cast<std::int32_t>(src_samples[(i0 + i1) >> 1]);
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
    std::uint64_t last_published_rev = ~std::uint64_t{0};
    const std::uint64_t publish_interval_cycles = freescope_timer_hz() / 100u; /* 100 Hz max IPC wave push (>60 Hz WS) */
    const std::uint64_t ui_refresh_cycles = freescope_timer_hz() / 3u;         /* 3 Hz live measurement/clock UI sync */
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
        const std::uint64_t start = freescope_timer_cycles();
        const bool newlyCommitted = stepAcquisition(start);
        if (newlyCommitted) {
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
        if (revChanged || ((model.resultTable().visible || (model.menuOpen() && model.page() == MenuPage::Measurement)) &&
                           (mid - last_ui_cycles) >= ui_refresh_cycles)) {
            publishUi();
            last_ui_cycles = mid;
            last_published_rev = model.revision();
        } else if (revChanged) {
            last_published_rev = model.revision();
        }
        endAllocationTracking();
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
    publishUi();
    if (xTaskCreate(scopeUiTask, "ScopeUI", 32768u, nullptr, tskIDLE_PRIORITY + 2u, nullptr) != pdPASS)
        for (;;) __asm__ volatile("wfi");
    vPortInstallFreeRTOSVectorTable();
    vTaskStartScheduler();
    return 1;
}
