#include "amp_cpu0_internal.hpp"

#include "amp_ipc.h"
#include "core_fft.hpp"
#include "deep_memory.hpp"
#include "display_dsp.hpp"
#include "ui_json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace freescope::amp::cpu0 {

using namespace freescope::c4;

namespace {

auto* const ipc = reinterpret_cast<volatile FreescopeAmpIpc*>(kIpcAddress);

} // namespace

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
        mixHash(static_cast<std::uint64_t>(model.channelTimebaseIndex(ch)));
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

    std::uint64_t ch_mv[4]{};
    std::int64_t ch_off_mv[4]{};
    for (std::size_t ch = 0u; ch < 4u; ++ch) {
        const auto& state = model.channels()[ch];
        const double probe = kProbeMults[std::clamp(state.probeRatioIndex, 0, 3)];
        const double sign = state.invert ? -1.0 : 1.0;
        if (state.enabled) {
            wave.channel_mask |= static_cast<std::uint8_t>(1u << ch);
            ++enabled_count;
        }
        const double vdiv_v = state.voltsPerDivision * probe;
        const double total_off_v = (state.offsetVolts * sign + state.offsetDivisions * state.voltsPerDivision) * probe;
        ch_mv[ch] = static_cast<std::uint64_t>(std::max<std::int64_t>(1, std::llround(vdiv_v * 1000.0)));
        ch_off_mv[ch] = static_cast<std::int64_t>(std::llround(total_off_v * 1000.0));
        wave.volts_per_div_uv[ch] = static_cast<std::uint32_t>(
            std::clamp(std::llround(vdiv_v * 1.0e6), 1LL, static_cast<long long>(UINT32_MAX)));
        wave.offset_uv[ch] = static_cast<std::int32_t>(
            std::clamp(std::llround(total_off_v * 1.0e6),
                       static_cast<long long>(INT32_MIN), static_cast<long long>(INT32_MAX)));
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
        const double ch_first_time = model.screenTimeForChannel(ch, 0.0);
        const double ch_time_span = model.screenTimeForChannel(ch, 1.0) - ch_first_time;
        const double ch_tb_sec = model.channelSecondsPerDivision(ch);
        const bool roll_cyclic = (ch_tb_sec >= 100e-3);
        const double first_pos = (captureView.triggerTimeSeconds + ch_first_time) * source.sampleRateHz -
                                 static_cast<double>(source.firstSample);
        const double step_pos = (ch_time_span > 0.0 ? ch_time_span : (static_cast<double>(source.sampleCount) / source.sampleRateHz)) *
                                source.sampleRateHz / static_cast<double>(FREESCOPE_AMP_POINTS - 1u);
        std::int64_t pos_q16 = static_cast<std::int64_t>(std::llround(first_pos * 65536.0));
        const std::int64_t step_q16 = static_cast<std::int64_t>(std::llround(step_pos * 65536.0));
        const std::size_t sample_count = source.sampleCount;
        const std::size_t max_idx = sample_count - 1u;
        const std::int64_t max_q16 = static_cast<std::int64_t>(max_idx) << 16;
        const std::int64_t record_q16 = static_cast<std::int64_t>(sample_count) << 16;
        const std::size_t roll_off = roll_cyclic ? (g_roll_sample_offset % sample_count) : 0u;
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
                ch_tb_sec <= 50e-9 && sample_count >= 8u) {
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
    const int baseLen = std::snprintf(wave.state_json, sizeof(wave.state_json),
        "{\"tb_ns\":%lu,\"ctb\":[%d,%d,%d,%d],\"rate\":%llu,\"hpos\":%ld,\"mdepth\":%u,\"srate\":%u,\"spts\":%u,\"swin\":%u,\"savg\":%u,\"sspan\":%u,\"atype\":%u,\"ttype\":%u,\"xy\":%u,\"ref\":%u,\"rval\":%u,\"rgen\":%lu,\"rch\":%u,\"rsrc\":%u,\"math\":%u,\"mop\":%u,\"lang\":%u,"
        "\"acq\":\"%s\",\"trig_src\":%u,\"trig_edge\":\"%s\",\"trig_mv\":%ld,\"model_revision\":%lu,"
        "\"pane_count\":%u,\"panes\":[%lu,%lu,%lu,%lu],\"cursor\":%u,\"menu\":%u,\"zoom\":%u,\"meas_on\":%u,\"sel\":%u,"
        "\"arr\":\"%s\",\"curx\":[%u,%u],\"pers\":%u,\"style\":%u,\"int\":%d,\"pgen\":%lu,\"ch\":["
        "{\"on\":%s,\"mv\":%llu,\"off\":%lld,\"c\":%u,\"inv\":%u,\"p\":%u},"
        "{\"on\":%s,\"mv\":%llu,\"off\":%lld,\"c\":%u,\"inv\":%u,\"p\":%u},"
        "{\"on\":%s,\"mv\":%llu,\"off\":%lld,\"c\":%u,\"inv\":%u,\"p\":%u},"
        "{\"on\":%s,\"mv\":%llu,\"off\":%lld,\"c\":%u,\"inv\":%u,\"p\":%u}],\"meas\":["
        "[%ld,%ld,%ld,%ld],[%ld,%ld,%ld,%ld],[%ld,%ld,%ld,%ld],[%ld,%ld,%ld,%ld]]",
        static_cast<unsigned long>(wave.timebase_ns_div),
        model.channelTimebaseIndex(0u), model.channelTimebaseIndex(1u),
        model.channelTimebaseIndex(2u), model.channelTimebaseIndex(3u),
        static_cast<unsigned long long>(wave.sample_rate_hz),
        static_cast<long>(std::lround(model.horizontalPositionDivisions() * 1000.0)),
        static_cast<unsigned>(model.memoryDepth()),
        static_cast<unsigned>(model.manualSampleRateIndex()),
        static_cast<unsigned>(model.spectrumFftSize()),
        static_cast<unsigned>(model.spectrumWindow()),
        static_cast<unsigned>(model.spectrumAvgMode()),
        static_cast<unsigned>(model.spectrumSpanIndex()),
        static_cast<unsigned>(model.acquisitionMode()),
        static_cast<unsigned>(model.triggerType()),
        model.xyMode() ? 1u : 0u,
        model.refEnabled() ? 1u : 0u,
        model.refValid() ? 1u : 0u,
        static_cast<unsigned long>(model.refGeneration()),
        static_cast<unsigned>(model.refChannel()),
        static_cast<unsigned>(model.refSource()),
        model.mathEnabled() ? 1u : 0u,
        static_cast<unsigned>(model.mathOperation()),
        model.isChinese() ? 1u : 0u,
        model.isRunning() ? "RUN" : "STOP",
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
        model.channels()[0].enabled ? "true" : "false", static_cast<unsigned long long>(ch_mv[0]), static_cast<long long>(ch_off_mv[0]), static_cast<unsigned>(model.channels()[0].coupling), model.channels()[0].invert ? 1u : 0u, kProbeInts[std::clamp(model.channels()[0].probeRatioIndex, 0, 3)],
        model.channels()[1].enabled ? "true" : "false", static_cast<unsigned long long>(ch_mv[1]), static_cast<long long>(ch_off_mv[1]), static_cast<unsigned>(model.channels()[1].coupling), model.channels()[1].invert ? 1u : 0u, kProbeInts[std::clamp(model.channels()[1].probeRatioIndex, 0, 3)],
        model.channels()[2].enabled ? "true" : "false", static_cast<unsigned long long>(ch_mv[2]), static_cast<long long>(ch_off_mv[2]), static_cast<unsigned>(model.channels()[2].coupling), model.channels()[2].invert ? 1u : 0u, kProbeInts[std::clamp(model.channels()[2].probeRatioIndex, 0, 3)],
        model.channels()[3].enabled ? "true" : "false", static_cast<unsigned long long>(ch_mv[3]), static_cast<long long>(ch_off_mv[3]), static_cast<unsigned>(model.channels()[3].coupling), model.channels()[3].invert ? 1u : 0u, kProbeInts[std::clamp(model.channels()[3].probeRatioIndex, 0, 3)],
        static_cast<long>(wave.meas_freq_hz[0]), static_cast<long>(wave.meas_vpp_uv[0]), static_cast<long>(wave.meas_rms_uv[0]), static_cast<long>(wave.meas_mean_uv[0]),
        static_cast<long>(wave.meas_freq_hz[1]), static_cast<long>(wave.meas_vpp_uv[1]), static_cast<long>(wave.meas_rms_uv[1]), static_cast<long>(wave.meas_mean_uv[1]),
        static_cast<long>(wave.meas_freq_hz[2]), static_cast<long>(wave.meas_vpp_uv[2]), static_cast<long>(wave.meas_rms_uv[2]), static_cast<long>(wave.meas_mean_uv[2]),
        static_cast<long>(wave.meas_freq_hz[3]), static_cast<long>(wave.meas_vpp_uv[3]), static_cast<long>(wave.meas_rms_uv[3]), static_cast<long>(wave.meas_mean_uv[3]));
    if (baseLen > 0 && static_cast<std::size_t>(baseLen) + 16u < sizeof(wave.state_json)) {
        std::size_t pos = static_cast<std::size_t>(baseLen);
        const std::size_t cap = sizeof(wave.state_json) - 2u; /* reserve closing "}" + '\0' */
        auto putStr = [&](const char* s) {
            while (*s != '\0' && pos < cap) wave.state_json[pos++] = *s++;
        };
        auto putEscaped = [&](std::string_view sv) {
            for (const char c : sv) {
                const auto uc = static_cast<unsigned char>(c);
                if (uc < 0x20u || uc == 0x7Fu) continue;
                if (c == '"' || c == '\\') {
                    if (pos + 2u > cap) break;
                    wave.state_json[pos++] = '\\';
                    wave.state_json[pos++] = c;
                } else {
                    if (pos + 1u > cap) break;
                    wave.state_json[pos++] = c;
                }
            }
        };
        putStr(",\"lbls\":[");
        for (std::size_t ch = 0u; ch < 4u; ++ch) {
            if (ch > 0u) putStr(",");
            putStr("[\"");
            putEscaped(model.channels()[ch].label.view());
            char xyBuf[32];
            std::snprintf(xyBuf, sizeof(xyBuf), "\",%u,%u]",
                          static_cast<unsigned>(model.channelLabelPosX(ch)),
                          static_cast<unsigned>(model.channelLabelPosY(ch)));
            putStr(xyBuf);
        }
        putStr("]");
        wave.state_json[pos++] = '}';
        wave.state_json[pos] = '\0';
    }
    /* Publish compact Ref waveform snapshot to IPC BEFORE wave/STATE? so any reader that sees
       a new rgen in STATE? is guaranteed to see the matching ref_snap already published. */
    static std::uint32_t lastRefPublishedGen = ~std::uint32_t{0};
    const std::uint32_t curRefGen = model.refGeneration();
    if (curRefGen != lastRefPublishedGen) {
        FreescopeAmpRefSnapshot snap{};
        ScopeModel::RefWaveformExport exp{};
        if (model.exportRefWaveform(exp)) {
            snap.valid = 1u;
            snap.channel = exp.channel;
            snap.peak_mode = exp.peakMode ? 1u : 0u;
            snap.inverted = exp.capturedInverted ? 1u : 0u;
            snap.ref_generation = curRefGen;
            snap.voltage_scale = exp.voltageScale;
            snap.start_time = exp.startTime;
            snap.span_seconds = exp.spanSeconds;
            snap.volts_per_div = exp.voltsPerDiv;
            snap.sec_per_div = exp.secPerDiv;
            for (std::size_t i = 0u; i < FREESCOPE_AMP_REF_SAMPLES; ++i) {
                snap.samples[i] = exp.samples[i];
            }
        }
        (void)freescope_amp_ref_publish(ipc, &snap);
        lastRefPublishedGen = curRefGen;
    }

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

} // namespace freescope::amp::cpu0
