#include "lvgl_port.h"
#include "../app/scene_engine.h"

#include "../bsp/cache.h"
#include "../bsp/timer.h"

#if defined(__has_include)
#if __has_include("lvgl.h")
#include "lvgl.h"
#define FREESCOPE_HAS_LVGL 1
#endif
#endif

static FreescopeLvglPort *active_port;
static FreescopeLvglFlushStats flush_stats;

#ifndef FREESCOPE_LVGL_DRAW_BUF_LINES
#define FREESCOPE_LVGL_DRAW_BUF_LINES 64u
#endif

#ifndef FREESCOPE_DEFAULT_RGB565
#define FREESCOPE_DEFAULT_RGB565 0
#endif

#if defined(FREESCOPE_HAS_LVGL)
static void copy_row(uint8_t *destination, const uint8_t *source, size_t size)
{
#if defined(__arm__) && defined(__ARM_NEON)
    while (size >= 32u) {
        __asm__ volatile("vld1.8 {d0-d3}, [%0]!\n\t"
                         "vst1.8 {d0-d3}, [%1]!\n\t"
                         : "+r"(source), "+r"(destination)
                         :
                         : "d0", "d1", "d2", "d3", "memory");
        size -= 32u;
    }
#endif
    while (size-- != 0u) {
        *destination++ = *source++;
    }
}
#endif

uint32_t freescope_lvgl_tick_ms(void)
{
    uint64_t cycles = freescope_timer_cycles();
    return (uint32_t)((cycles * 1000ull) / freescope_timer_hz());
}

#if FREESCOPE_HAS_LVGL
static FreescopeCacheRange dirty_ranges[FREESCOPE_HEIGHT];

static void flush_to_ddr(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    const uint32_t bytes_per_pixel = active_port->rgb565 != 0u ? 2u : 4u;
    const uint32_t width = (uint32_t)lv_area_get_width(area);
    const uint32_t rows = (uint32_t)lv_area_get_height(area);
    const uint32_t source_stride = width * bytes_per_pixel;
    uint8_t *destination = active_port->framebuffer + (size_t)area->y1 * active_port->stride_bytes +
                           (size_t)area->x1 * bytes_per_pixel;
    size_t range_count = rows;

    const uint64_t copy_start = freescope_timer_cycles();
    for (uint32_t row = 0; row < rows; ++row) {
        copy_row(destination, pixels, source_stride);
        dirty_ranges[row] = (FreescopeCacheRange){ destination, source_stride };
        destination += active_port->stride_bytes;
        pixels += source_stride;
    }
    const uint64_t copy_end = freescope_timer_cycles();
    const uint64_t clean_start = copy_end;
    freescope_cache_clean_ranges(dirty_ranges, range_count);
    const uint64_t clean_end = freescope_timer_cycles();

    flush_stats.flush_calls++;
    flush_stats.dirty_pixels += (uint64_t)width * rows;
    flush_stats.copy_cycles += copy_end - copy_start;
    flush_stats.clean_cycles += clean_end - clean_start;
    for (size_t row = 0u; row < range_count; ++row) {
        uintptr_t start = (uintptr_t)dirty_ranges[row].address & ~(uintptr_t)31u;
        uintptr_t end = ((uintptr_t)dirty_ranges[row].address + dirty_ranges[row].size + 31u) & ~(uintptr_t)31u;
        flush_stats.cache_lines += (end - start) / 32u;
    }
    lv_display_flush_ready(display);
}
#endif

void freescope_lvgl_port_init(FreescopeLvglPort *port)
{
    active_port = port;
    freescope_timer_init();
#if FREESCOPE_HAS_LVGL
    static uint8_t draw_buffer_a[FREESCOPE_WIDTH * FREESCOPE_LVGL_DRAW_BUF_LINES *
                                 (FREESCOPE_DEFAULT_RGB565 ? 2u : 4u)] __attribute__((aligned(64)));
    static uint8_t draw_buffer_b[FREESCOPE_WIDTH * FREESCOPE_LVGL_DRAW_BUF_LINES *
                                 (FREESCOPE_DEFAULT_RGB565 ? 2u : 4u)] __attribute__((aligned(64)));
    lv_init();
#if !defined(FREESCOPE_C3_DETERMINISTIC_TICK)
    lv_tick_set_cb(freescope_lvgl_tick_ms);
#endif
    lv_display_t *display = lv_display_create((int32_t)port->width, (int32_t)port->height);
    lv_display_set_color_format(display, port->rgb565 != 0u ? LV_COLOR_FORMAT_RGB565 : LV_COLOR_FORMAT_XRGB8888);
    size_t buffer_size = (size_t)port->width * FREESCOPE_LVGL_DRAW_BUF_LINES *
                         (port->rgb565 != 0u ? 2u : 4u);
    lv_display_set_buffers(display, draw_buffer_a, draw_buffer_b, (uint32_t)buffer_size,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush_to_ddr);
#else
    (void)port;
#endif
}

void freescope_lvgl_port_reset_stats(void)
{
    flush_stats = (FreescopeLvglFlushStats){0};
}

void freescope_lvgl_port_get_stats(FreescopeLvglFlushStats *stats)
{
    *stats = flush_stats;
}
