#include "c3_benchmark.h"

#include "lvgl_port.h"
#include "timer.h"

#include "lvgl.h"

#include <stddef.h>
#include <stdint.h>

static uint32_t cycles_to_us(uint32_t cycles, uint32_t timer_hz)
{
    return (uint32_t)(((uint64_t)cycles * 1000000ull + timer_hz / 2u) / timer_hz);
}

static uint32_t mean(const uint32_t *values, uint32_t count)
{
    uint64_t sum = 0u;
    for (uint32_t index = 0u; index < count; ++index) {
        sum += values[index];
    }
    return (uint32_t)(sum / count);
}

static void sort_samples(uint32_t *sorted, const uint32_t *values, uint32_t count)
{
    for (uint32_t index = 0u; index < count; ++index) {
        sorted[index] = values[index];
    }
    for (uint32_t left = 0u; left < count; ++left) {
        for (uint32_t right = left + 1u; right < count; ++right) {
            if (sorted[right] < sorted[left]) {
                uint32_t swap = sorted[left];
                sorted[left] = sorted[right];
                sorted[right] = swap;
            }
        }
    }
}

static uint32_t percentile95(const uint32_t *values, uint32_t count)
{
    uint32_t sorted[FREESCOPE_SCOPE_FRAMES_PER_PHASE];
    sort_samples(sorted, values, count);
    return sorted[(count * 95u + 99u) / 100u - 1u];
}

static void summarize_values(const uint32_t *values, uint32_t count, uint32_t *mean_value,
                             uint32_t *min_value, uint32_t *max_value, uint32_t *p95_value)
{
    *mean_value = mean(values, count);
    *min_value = values[0];
    *max_value = values[0];
    for (uint32_t index = 1u; index < count; ++index) {
        if (values[index] < *min_value) {
            *min_value = values[index];
        }
        if (values[index] > *max_value) {
            *max_value = values[index];
        }
    }
    *p95_value = percentile95(values, count);
}

FreescopeC3FrameSample freescope_c3_render_frame(FreescopeScopeScene *scene,
                                                  FreescopeScopePhase phase,
                                                  uint32_t frame)
{
    FreescopeC3FrameSample sample = {0};
    FreescopeLvglFlushStats before;
    FreescopeLvglFlushStats after;
    freescope_lvgl_port_get_stats(&before);

    sample.frame_start_cycles = freescope_timer_cycles();
    freescope_scope_scene_step(scene, phase, frame);
    uint64_t update_end = freescope_timer_cycles();
    uint64_t render_start = update_end;
    (void)lv_timer_handler();
    uint64_t render_end = freescope_timer_cycles();

    freescope_lvgl_port_get_stats(&after);
    sample.update_cycles = (uint32_t)(update_end - sample.frame_start_cycles);
    sample.copy_cycles = (uint32_t)(after.copy_cycles - before.copy_cycles);
    sample.clean_cycles = (uint32_t)(after.clean_cycles - before.clean_cycles);
    uint64_t elapsed_render = render_end - render_start;
    uint64_t flush_elapsed = (uint64_t)sample.copy_cycles + sample.clean_cycles;
    sample.render_cycles = (uint32_t)(elapsed_render > flush_elapsed ? elapsed_render - flush_elapsed : 0u);
    sample.total_cycles = (uint32_t)(render_end - sample.frame_start_cycles);
    sample.flush_calls = after.flush_calls - before.flush_calls;
    sample.dirty_pixels = (uint32_t)(after.dirty_pixels - before.dirty_pixels);
    sample.cache_lines = (uint32_t)(after.cache_lines - before.cache_lines);
    return sample;
}

void freescope_c3_finish_frame(FreescopeC3FrameSample *sample)
{
    sample->total_cycles = (uint32_t)(freescope_timer_cycles() - sample->frame_start_cycles);
}

void freescope_c3_summarize_phase(FreescopeC3PhaseResult *result,
                                  const FreescopeC3FrameSample *samples,
                                  uint32_t phase_crc32, uint32_t expected_crc32,
                                  uint32_t peak_used_bytes, uint32_t max_fragmentation_pct,
                                  uint32_t timer_hz)
{
    uint32_t updates[FREESCOPE_SCOPE_FRAMES_PER_PHASE];
    uint32_t renders[FREESCOPE_SCOPE_FRAMES_PER_PHASE];
    uint32_t copies[FREESCOPE_SCOPE_FRAMES_PER_PHASE];
    uint32_t cleans[FREESCOPE_SCOPE_FRAMES_PER_PHASE];
    uint32_t totals[FREESCOPE_SCOPE_FRAMES_PER_PHASE];
    uint64_t update_sum = 0u;
    uint64_t render_sum = 0u;
    uint64_t copy_sum = 0u;
    uint64_t clean_sum = 0u;
    uint64_t total_sum = 0u;
    uint64_t framebuffers_us = 0u;
    uint32_t within_60 = 0u;
    uint32_t within_30 = 0u;
    *result = (FreescopeC3PhaseResult){0};
    result->frames = FREESCOPE_SCOPE_FRAMES_PER_PHASE;
    result->crc32 = phase_crc32;
    result->crc_pass = phase_crc32 == expected_crc32 ? 1u : 0u;
    result->lvgl_peak_used_bytes = peak_used_bytes;
    result->lvgl_max_fragmentation_pct = max_fragmentation_pct;

    for (uint32_t index = 0u; index < result->frames; ++index) {
        const FreescopeC3FrameSample *sample = &samples[index];
        updates[index] = sample->update_cycles;
        renders[index] = sample->render_cycles;
        copies[index] = sample->copy_cycles;
        cleans[index] = sample->clean_cycles;
        totals[index] = sample->total_cycles;
        update_sum += updates[index];
        render_sum += renders[index];
        copy_sum += copies[index];
        clean_sum += cleans[index];
        total_sum += totals[index];
        framebuffers_us += cycles_to_us(totals[index], timer_hz);
        result->flush_calls += sample->flush_calls;
        result->dirty_pixels += sample->dirty_pixels;
        result->cache_lines += sample->cache_lines;
        if (sample->dirty_pixels != 0u) {
            result->active_frames++;
            if ((uint64_t)totals[index] * 1000000ull <= (uint64_t)timer_hz * 16670ull) {
                within_60++;
            }
            if ((uint64_t)totals[index] * 1000000ull <= (uint64_t)timer_hz * 33330ull) {
                within_30++;
            }
        }
        else {
            result->zero_flush_frames++;
        }
    }

    summarize_values(updates, result->frames,
                     &result->mean_update_cycles, &result->min_update_cycles,
                     &result->max_update_cycles, &result->p95_update_cycles);
    summarize_values(renders, result->frames,
                     &result->mean_render_cycles, &result->min_render_cycles,
                     &result->max_render_cycles, &result->p95_render_cycles);
    summarize_values(copies, result->frames,
                     &result->mean_copy_cycles, &result->min_copy_cycles,
                     &result->max_copy_cycles, &result->p95_copy_cycles);
    summarize_values(cleans, result->frames,
                     &result->mean_clean_cycles, &result->min_clean_cycles,
                     &result->max_clean_cycles, &result->p95_clean_cycles);
    summarize_values(totals, result->frames,
                     &result->mean_total_cycles, &result->min_total_cycles,
                     &result->max_total_cycles, &result->p95_total_cycles);

    result->mean_update_cycles = (uint32_t)(update_sum / result->frames);
    result->mean_render_cycles = (uint32_t)(render_sum / result->frames);
    result->mean_copy_cycles = (uint32_t)(copy_sum / result->frames);
    result->mean_clean_cycles = (uint32_t)(clean_sum / result->frames);
    result->mean_total_cycles = (uint32_t)(total_sum / result->frames);
    result->mean_update_us = cycles_to_us(result->mean_update_cycles, timer_hz);
    result->mean_render_us = cycles_to_us(result->mean_render_cycles, timer_hz);
    result->mean_copy_us = cycles_to_us(result->mean_copy_cycles, timer_hz);
    result->mean_clean_us = cycles_to_us(result->mean_clean_cycles, timer_hz);
    result->mean_total_us = cycles_to_us(result->mean_total_cycles, timer_hz);
    result->p95_total_us = cycles_to_us(result->p95_total_cycles, timer_hz);
    result->headless_framebuffer_fps_milli = framebuffers_us == 0u ? 0u :
        (uint32_t)(((uint64_t)result->frames * 1000000000ull + framebuffers_us / 2u) / framebuffers_us);
    result->active_frames_within_60fps_pct = result->active_frames == 0u ? 0u :
        (within_60 * 100u) / result->active_frames;
    result->active_frames_within_30fps_pct = result->active_frames == 0u ? 0u :
        (within_30 * 100u) / result->active_frames;
}
