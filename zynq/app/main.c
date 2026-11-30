#include "scene_engine.h"
#include "expected_crc.h"

#include "../bsp/cache.h"
#include "../bsp/result_writer.h"
#include "../bsp/timer.h"

#include <stdint.h>

#ifndef FREESCOPE_BENCHMARK_FRAMES
#define FREESCOPE_BENCHMARK_FRAMES 12u
#endif

#ifndef FREESCOPE_DEFAULT_RGB565
#define FREESCOPE_DEFAULT_RGB565 0
#endif

#ifndef FREESCOPE_DIRTY_FLUSH
#define FREESCOPE_DIRTY_FLUSH 0
#endif

#ifndef FREESCOPE_VERIFY_DDR
#define FREESCOPE_VERIFY_DDR 0
#endif

#define FREESCOPE_FRAMEBUFFER_ADDRESS 0x10000000u
#define FREESCOPE_SCU_CONTROL_ADDRESS 0xF8F00000u
#define FREESCOPE_PL310_CONTROL_ADDRESS 0xF8F02100u
#define FREESCOPE_PL310_AUXILIARY_ADDRESS 0xF8F02104u
#define FREESCOPE_PL310_TAG_RAM_ADDRESS 0xF8F02108u
#define FREESCOPE_PL310_DATA_RAM_ADDRESS 0xF8F0210Cu

#if FREESCOPE_DIRTY_FLUSH
enum { DirtyRectCapacity = 2 * FREESCOPE_PARTIAL_RECT_COUNT };

static void clean_framebuffer(FreescopeScene scene, uint32_t frame,
                              FreescopePixelFormat format, uint8_t *framebuffer, uint32_t stride)
{
    FreescopeDirtyRect rectangles[DirtyRectCapacity];
    size_t count = freescope_scene_dirty_rectangles(scene, frame, FREESCOPE_BENCHMARK_FRAMES,
                                                     rectangles, DirtyRectCapacity);
    if (count == 0u) {
        freescope_cache_clean_range(framebuffer, freescope_framebuffer_bytes(format));
        return;
    }

    const size_t pixel_bytes = freescope_pixel_bytes(format);
    FreescopeCacheRange ranges[DirtyRectCapacity * FREESCOPE_PARTIAL_RECT_HEIGHT];
    size_t range_count = 0;
    for (uint32_t row = 0; row < FREESCOPE_HEIGHT; ++row) {
        size_t starts[DirtyRectCapacity];
        size_t ends[DirtyRectCapacity];
        size_t spans = 0;
        for (size_t index = 0; index < count; ++index) {
            const FreescopeDirtyRect *rect = &rectangles[index];
            if (row - rect->top >= rect->height) {
                continue;
            }
            size_t begin = (rect->left * pixel_bytes) & ~(size_t)31u;
            size_t end = ((rect->left + rect->width) * pixel_bytes + 31u) & ~(size_t)31u;
            size_t pos = spans++;
            while (pos > 0u && starts[pos - 1u] > begin) {
                starts[pos] = starts[pos - 1u];
                ends[pos] = ends[pos - 1u];
                --pos;
            }
            starts[pos] = begin;
            ends[pos] = end;
        }
        for (size_t span = 0; span < spans;) {
            size_t begin = starts[span];
            size_t end = ends[span++];
            while (span < spans && starts[span] <= end) {
                if (ends[span] > end) {
                    end = ends[span];
                }
                ++span;
            }
            ranges[range_count++] = (FreescopeCacheRange){
                framebuffer + (size_t)row * stride + begin, end - begin
            };
        }
    }
    freescope_cache_clean_ranges(ranges, range_count);
}
#endif

static uint32_t cycles_to_us(uint64_t cycles, uint32_t timer_hz)
{
    return (uint32_t)((cycles * 1000000ull + timer_hz / 2u) / timer_hz);
}

static uint32_t fps_milli(uint32_t frames, uint64_t cycles, uint32_t timer_hz)
{
    if (cycles == 0u) {
        return 0u;
    }
    return (uint32_t)(((uint64_t)frames * timer_hz * 1000ull + cycles / 2u) / cycles);
}

static uint32_t percentile95(const uint32_t *samples, uint32_t count)
{
    uint32_t sorted[FREESCOPE_BENCHMARK_FRAMES];
    for (uint32_t index = 0; index < count; ++index) {
        sorted[index] = samples[index];
    }
    for (uint32_t left = 0; left < count; ++left) {
        for (uint32_t right = left + 1u; right < count; ++right) {
            if (sorted[right] < sorted[left]) {
                uint32_t swap = sorted[left];
                sorted[left] = sorted[right];
                sorted[right] = swap;
            }
        }
    }
    uint32_t position = (count * 95u + 99u) / 100u;
    if (position == 0u) {
        position = 1u;
    }
    return sorted[position - 1u];
}

static void run_scene(volatile FreescopeResults *results,
                      FreescopeScene scene,
                      FreescopePixelFormat format,
                      uint8_t *framebuffer,
                      uint32_t stride,
                      uint32_t timer_hz)
{
    uint32_t render_samples[FREESCOPE_BENCHMARK_FRAMES];
    uint32_t framebuffer_samples[FREESCOPE_BENCHMARK_FRAMES];
    uint64_t render_sum = 0u;
    uint64_t flush_sum = 0u;
    uint64_t framebuffer_sum = 0u;
    uint32_t render_min = 0xffffffffu;
    uint32_t render_max = 0u;
    uint32_t framebuffer_min = 0xffffffffu;
    uint32_t framebuffer_max = 0u;
    for (uint32_t frame = 0; frame < FREESCOPE_BENCHMARK_FRAMES; ++frame) {
        uint64_t render_start = freescope_timer_cycles();
        freescope_render_scene(scene, frame, FREESCOPE_BENCHMARK_FRAMES, format, framebuffer, stride);
        uint64_t render_end = freescope_timer_cycles();
        uint64_t flush_start = render_end;
#if FREESCOPE_DIRTY_FLUSH
        clean_framebuffer(scene, frame, format, framebuffer, stride);
#else
        freescope_cache_clean_range(framebuffer, freescope_framebuffer_bytes(format));
#endif
        uint64_t flush_end = freescope_timer_cycles();
        uint32_t render_cycles = (uint32_t)(render_end - render_start);
        uint32_t framebuffer_cycles = (uint32_t)(flush_end - render_start);
        render_samples[frame] = render_cycles;
        framebuffer_samples[frame] = framebuffer_cycles;
        render_sum += render_cycles;
        flush_sum += flush_end - flush_start;
        framebuffer_sum += framebuffer_cycles;
        if (render_cycles < render_min) {
            render_min = render_cycles;
        }
        if (render_cycles > render_max) {
            render_max = render_cycles;
        }
        if (framebuffer_cycles < framebuffer_min) {
            framebuffer_min = framebuffer_cycles;
        }
        if (framebuffer_cycles > framebuffer_max) {
            framebuffer_max = framebuffer_cycles;
        }
    }
    FreescopeSceneResult *entry = (FreescopeSceneResult *)&results->scenes[scene];
    entry->frames = FREESCOPE_BENCHMARK_FRAMES;
    entry->render_cycles = render_sum;
    entry->flush_cycles = flush_sum;
    entry->mean_render_cycles = (uint32_t)(render_sum / FREESCOPE_BENCHMARK_FRAMES);
    entry->min_render_cycles = render_min;
    entry->max_render_cycles = render_max;
    entry->p95_render_cycles = percentile95(render_samples, FREESCOPE_BENCHMARK_FRAMES);
    entry->mean_framebuffer_cycles = (uint32_t)(framebuffer_sum / FREESCOPE_BENCHMARK_FRAMES);
    entry->min_framebuffer_cycles = framebuffer_min;
    entry->max_framebuffer_cycles = framebuffer_max;
    entry->p95_framebuffer_cycles = percentile95(framebuffer_samples, FREESCOPE_BENCHMARK_FRAMES);
    entry->mean_render_us = cycles_to_us(entry->mean_render_cycles, timer_hz);
    entry->min_render_us = cycles_to_us(render_min, timer_hz);
    entry->max_render_us = cycles_to_us(render_max, timer_hz);
    entry->p95_render_us = cycles_to_us(entry->p95_render_cycles, timer_hz);
    entry->mean_framebuffer_us = cycles_to_us(entry->mean_framebuffer_cycles, timer_hz);
    entry->min_framebuffer_us = cycles_to_us(framebuffer_min, timer_hz);
    entry->max_framebuffer_us = cycles_to_us(framebuffer_max, timer_hz);
    entry->p95_framebuffer_us = cycles_to_us(entry->p95_framebuffer_cycles, timer_hz);
    entry->render_fps_milli = fps_milli(FREESCOPE_BENCHMARK_FRAMES, render_sum, timer_hz);
    entry->framebuffer_fps_milli = fps_milli(FREESCOPE_BENCHMARK_FRAMES, framebuffer_sum, timer_hz);
#if FREESCOPE_VERIFY_DDR
    freescope_cache_invalidate_range(framebuffer, freescope_framebuffer_bytes(format));
#endif
    entry->crc32 = freescope_crc32(framebuffer, freescope_framebuffer_bytes(format));
    entry->heap_bytes = 0u;
    entry->pool_bytes = 0u;
    entry->crc_pass = freescope_expected_crc[format][scene] == entry->crc32 ? 1u : 0u;
}

int main(void)
{
    const FreescopePixelFormat format = FREESCOPE_DEFAULT_RGB565 != 0
                                            ? FREESCOPE_PIXEL_RGB565
                                            : FREESCOPE_PIXEL_XRGB8888;
    const uint32_t stride = FREESCOPE_WIDTH * (uint32_t)freescope_pixel_bytes(format);
    uint8_t *framebuffer = (uint8_t *)FREESCOPE_FRAMEBUFFER_ADDRESS;
    volatile FreescopeResults *results = (volatile FreescopeResults *)FREESCOPE_RESULT_ADDRESS;
    volatile FreescopeHardwareSnapshot *hardware_snapshot =
        (volatile FreescopeHardwareSnapshot *)FREESCOPE_HARDWARE_SNAPSHOT_ADDRESS;

    freescope_timer_init();
    freescope_cache_enable();
    freescope_results_reset((FreescopeResults *)results, format, FREESCOPE_BENCHMARK_FRAMES);
    results->ps7_init_status = 0u;
    for (uint32_t scene = 0; scene < FREESCOPE_SCENE_COUNT; ++scene) {
        run_scene(results, (FreescopeScene)scene, format, framebuffer, stride, freescope_timer_hz());
    }
    freescope_results_store(results);
    freescope_cache_clean_range((const void *)results, sizeof(*results));
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(hardware_snapshot->sctlr));
    __asm__ volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(hardware_snapshot->ttbr0));
    __asm__ volatile("mrc p15, 0, %0, c3, c0, 0" : "=r"(hardware_snapshot->domain_access));
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(hardware_snapshot->actlr));
    hardware_snapshot->scu_control = *(volatile uint32_t *)FREESCOPE_SCU_CONTROL_ADDRESS;
    hardware_snapshot->l2_control = *(volatile uint32_t *)FREESCOPE_PL310_CONTROL_ADDRESS;
    hardware_snapshot->l2_auxiliary = *(volatile uint32_t *)FREESCOPE_PL310_AUXILIARY_ADDRESS;
    hardware_snapshot->l2_tag_ram = *(volatile uint32_t *)FREESCOPE_PL310_TAG_RAM_ADDRESS;
    hardware_snapshot->l2_data_ram = *(volatile uint32_t *)FREESCOPE_PL310_DATA_RAM_ADDRESS;
    freescope_cache_clean_range((const void *)hardware_snapshot, sizeof(*hardware_snapshot));
    __asm__ volatile("bkpt #0" ::: "memory");
    freescope_cache_disable();
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(hardware_snapshot->final_sctlr));
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(hardware_snapshot->final_actlr));
    hardware_snapshot->final_scu_control = *(volatile uint32_t *)FREESCOPE_SCU_CONTROL_ADDRESS;
    hardware_snapshot->final_l2_control = *(volatile uint32_t *)FREESCOPE_PL310_CONTROL_ADDRESS;
    __asm__ volatile("dsb sy" ::: "memory");
    __asm__ volatile("bkpt #1" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe");
    }
}
