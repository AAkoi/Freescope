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

uint32_t freescope_lvgl_tick_ms(void)
{
    uint64_t cycles = freescope_timer_cycles();
    return (uint32_t)((cycles * 1000ull) / freescope_timer_hz());
}

#if FREESCOPE_HAS_LVGL
static void flush_to_ddr(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    const uint32_t bytes_per_pixel = active_port->rgb565 != 0u ? 2u : 4u;
    const uint32_t width = (uint32_t)lv_area_get_width(area);
    const uint32_t rows = (uint32_t)lv_area_get_height(area);
    const uint32_t source_stride = width * bytes_per_pixel;
    uint8_t *destination = active_port->framebuffer + (size_t)area->y1 * active_port->stride_bytes +
                           (size_t)area->x1 * bytes_per_pixel;
    for (uint32_t row = 0; row < rows; ++row) {
        for (uint32_t byte = 0; byte < source_stride; ++byte) {
            destination[byte] = pixels[byte];
        }
        freescope_cache_clean_range(destination, source_stride);
        destination += active_port->stride_bytes;
        pixels += source_stride;
    }
    lv_display_flush_ready(display);
}
#endif

void freescope_lvgl_port_init(FreescopeLvglPort *port)
{
    active_port = port;
    freescope_timer_init();
#if FREESCOPE_HAS_LVGL
    static uint8_t draw_buffer_a[FREESCOPE_WIDTH * 32u * 4u];
    static uint8_t draw_buffer_b[FREESCOPE_WIDTH * 32u * 4u];
    lv_init();
    lv_tick_set_cb(freescope_lvgl_tick_ms);
    lv_display_t *display = lv_display_create((int32_t)port->width, (int32_t)port->height);
    lv_display_set_color_format(display, port->rgb565 != 0u ? LV_COLOR_FORMAT_RGB565 : LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(display, draw_buffer_a, draw_buffer_b, sizeof(draw_buffer_a), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush_to_ddr);
#else
    (void)port;
#endif
}
