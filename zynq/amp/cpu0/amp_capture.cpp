#include "amp_cpu0_internal.hpp"

#include "capture_pipeline.hpp"
#include "deep_memory.hpp"

extern "C" {
#include "cache.h"
#include "timer.h"
}

#include <algorithm>
#include <arm_neon.h>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace freescope::amp::cpu0 {

using namespace freescope::c4;

bool single_shot_armed = false;
std::uint64_t single_armed_rev = 0u;
bool deep_config_dirty = false;
std::size_t deep_last_depth = 0u;
double deep_last_tb = 0.0;
std::size_t g_roll_sample_offset = 0u;

namespace {

auto* const framebuffer = reinterpret_cast<std::uint16_t*>(kFramebufferAddress);
auto* const background = reinterpret_cast<std::uint16_t*>(kBackgroundAddress);
std::uint32_t capture_index;
bool deep_mode_active = false;
std::uint64_t deep_last_trig_hash = 0u;
std::uint64_t deep_revision = 1000u;
std::uint32_t deep_tick_counter = 0u;
double g_roll_phase_sec = 0.0;
std::uint32_t g_roll_last_us = 0u;

constexpr std::size_t kAmpHistoryCapacity = 8u;
constexpr std::size_t kAmpHistoryPoints = 4096u;
struct AmpHistorySlot {
    std::uint64_t frameIndex = 0u;
    ExternalCaptureView view{};
    std::int16_t samples[kChannelCount][kAmpHistoryPoints]{};
};
AmpHistorySlot g_history_slots[kAmpHistoryCapacity]{};
std::uint64_t g_history_seq = 0u;
bool g_history_browse_active = false;
std::size_t g_history_active_slot = 0u;

void pushAmpHistoryFrame(const ExternalCaptureView& src)
{
    if (src.channelCount == 0u) {
        return;
    }
    const std::uint64_t nextSeq = ++g_history_seq;
    auto& slot = g_history_slots[(nextSeq - 1u) % kAmpHistoryCapacity];
    slot.frameIndex = nextSeq;
    slot.view = src;
    slot.view.channelCount = std::min<std::size_t>(src.channelCount, kChannelCount);
    for (std::size_t ch = 0u; ch < slot.view.channelCount; ++ch) {
        const auto& sCh = src.channels[ch];
        auto& dCh = slot.view.channels[ch];
        dCh = sCh;
        dCh.maximumSamples = nullptr;
        if (sCh.samples == nullptr || sCh.sampleCount == 0u) {
            dCh.samples = slot.samples[ch];
            dCh.sampleCount = 0u;
            continue;
        }
        if (sCh.sampleCount <= kAmpHistoryPoints) {
            std::memcpy(slot.samples[ch], sCh.samples, sCh.sampleCount * sizeof(std::int16_t));
            dCh.samples = slot.samples[ch];
            dCh.sampleCount = sCh.sampleCount;
        } else {
            const std::size_t stride = std::max<std::size_t>(1u, sCh.sampleCount / kAmpHistoryPoints);
            const std::size_t outCount = std::min<std::size_t>(kAmpHistoryPoints, sCh.sampleCount / stride);
            for (std::size_t i = 0u; i < outCount; ++i) {
                slot.samples[ch][i] = sCh.samples[i * stride];
            }
            dCh.samples = slot.samples[ch];
            dCh.sampleCount = outCount;
            dCh.sampleRateHz = sCh.sampleRateHz / static_cast<double>(stride);
            dCh.firstSample = sCh.firstSample / static_cast<std::int64_t>(stride);
        }
    }
    const std::uint64_t oldest = nextSeq > kAmpHistoryCapacity
                                     ? (nextSeq - kAmpHistoryCapacity + 1u)
                                     : 1u;
    model.setExternalHistoryRange(oldest, nextSeq, nextSeq);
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
    mix(static_cast<std::uint64_t>(m.manualSampleRateIndex()));
    mix(static_cast<std::uint64_t>(std::llround(m.maxAdcSampleRateHz())));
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
    cfg.requestedSampleRateHz = m.manualSampleRateHz();
    cfg.maxSampleRateHz = m.maxAdcSampleRateHz();
    return cfg;
}

std::size_t effectiveAmpTargetDepth(const ScopeModel& m)
{
    std::size_t depth = m.targetRecordLength();
    if (m.memoryDepth() == MemoryDepth::Auto && m.spectrumEnabled()) {
        const std::size_t fftPts = m.spectrumFftPointCount();
        if (fftPts > depth) {
            depth = fftPts;
        }
    }
    return depth;
}

bool wantDeepCaptureForCurrentSettings()
{
    const std::size_t targetDepth = effectiveAmpTargetDepth(model);
    const double tb = maxActiveTimebase(model);
    const double shallowSpan = static_cast<double>(kCapturePoints) / 250.0e6;
    const bool nonDefaultTrigger =
        (model.triggerType() != TriggerType::Edge) ||
        (model.triggerSource() != 0u) ||
        (model.triggerSlope() != TriggerSlope::Rising) ||
        (std::fabs(model.triggerLevelVolts()) > 1e-6) ||
        (model.captureMode() != CaptureMode::Auto);
    const bool customRate = (model.manualSampleRateIndex() != 0u) || (model.maxAdcSampleRateHz() > 250.0e6);
    return deepMemoryPool().attached() &&
           ((targetDepth > kCapturePoints) || (10.0 * tb > shallowSpan) || nonDefaultTrigger || customRate);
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

} // namespace

const ExternalCaptureView& activeCaptureView()
{
    if (g_history_browse_active && g_history_active_slot < kAmpHistoryCapacity &&
        g_history_slots[g_history_active_slot].frameIndex > 0u) {
        return g_history_slots[g_history_active_slot].view;
    }
    if (deep_mode_active && deepMemoryPool().attached() && deepMemoryPool().activeSampleCount() >= 2u) {
        return deepMemoryPool().captureView();
    }
    return captureSlot(capture_index).view;
}

bool selectInstrumentHistoryFrame(std::uint64_t frameIndex)
{
    if (frameIndex == 0u) {
        return false;
    }
    for (std::size_t i = 0u; i < kAmpHistoryCapacity; ++i) {
        auto& slot = g_history_slots[i];
        if (slot.frameIndex == frameIndex && slot.view.channelCount > 0u) {
            g_history_browse_active = true;
            g_history_active_slot = i;
            ExternalCaptureView v = slot.view;
            v.revision = ++deep_revision;
            return model.ingestExternalCapture(v);
        }
    }
    return false;
}

void prepareInstrumentAutoSet()
{
    single_shot_armed = false;
    /* Switch out of any decimated deep-memory capture to the full-rate 250 MSa/s slot
       BEFORE ScopeModel::autoset() measures the signal, so all entry points (touchscreen,
       STM32 key, SCPI) run AutoSet once on unaliased data with coherent activeCaptureView(). */
    const auto& curView = activeCaptureView();
    if (curView.channelCount > 0u && curView.channels[0].sampleRateHz < 249.0e6) {
        deep_mode_active = false;
        capture_index = 0u;
        deepMemoryPool().cancelStaging();
        (void)model.ingestExternalCapture(captureSlot(0u).view);
    }
    deep_config_dirty = true;
}

double maxActiveTimebase(const ScopeModel& m)
{
    double maxTb = 0.0;
    for (std::size_t ch = 0u; ch < kChannelCount; ++ch) {
        if (m.channels()[ch].enabled) {
            maxTb = std::max(maxTb, m.channelSecondsPerDivision(ch));
        }
    }
    return maxTb > 0.0 ? maxTb : m.secondsPerDivision();
}

void updateRollOffset(std::uint32_t nowUs)
{
    const ExternalCaptureView& active = activeCaptureView();
    const std::size_t sampleCount = (active.channelCount > 0u) ? active.channels[0].sampleCount : 0u;
    const double fs = (active.channelCount > 0u && active.channels[0].sampleRateHz > 0.0)
        ? active.channels[0].sampleRateHz : 250.0e6;
    const double recordDur = (sampleCount > 0u)
        ? std::max(1e-6, static_cast<double>(sampleCount) / fs) : 1.0;
    const double maxTb = maxActiveTimebase(model);

    if (model.isRunning() && maxTb >= 100e-3) {
        if (g_roll_last_us != 0u) {
            const std::uint32_t dt_us = static_cast<std::uint32_t>(nowUs - g_roll_last_us);
            if (dt_us < 500000u) {
                g_roll_phase_sec += static_cast<double>(dt_us) * 1.0e-6;
            }
        }
        g_roll_phase_sec = std::fmod(g_roll_phase_sec, recordDur);
        if (g_roll_phase_sec < 0.0) g_roll_phase_sec += recordDur;
        g_roll_last_us = nowUs;
    } else if (maxTb < 100e-3) {
        g_roll_phase_sec = 0.0;
        g_roll_last_us = 0u;
    } else {
        /* STOP in slow timebase (>= 100 ms/div): freeze g_roll_phase_sec cleanly. */
        g_roll_last_us = 0u;
    }

    if (maxTb >= 100e-3 && sampleCount > 0u) {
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
    g_history_browse_active = false;

    const std::size_t targetDepth = effectiveAmpTargetDepth(model);
    const double tb = maxActiveTimebase(model);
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
        pushAmpHistoryFrame(v);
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
        pushAmpHistoryFrame(v);
        if (single_shot_armed && deepMemoryPool().revision() > single_armed_rev) {
            single_shot_armed = false;
            if (model.isRunning()) model.dispatch(UiAction::RunStop);
        }
        return true;
    }
    return false;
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
    invalidateUiRevision();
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

} // namespace freescope::amp::cpu0
