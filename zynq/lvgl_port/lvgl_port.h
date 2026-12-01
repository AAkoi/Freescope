#ifndef FREESCOPE_LVGL_PORT_H
#define FREESCOPE_LVGL_PORT_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *framebuffer;
    uint32_t stride_bytes;
    uint32_t width;
    uint32_t height;
    uint32_t rgb565;
} FreescopeLvglPort;

typedef struct {
    uint32_t flush_calls;
    uint64_t dirty_pixels;
    uint64_t cache_lines;
    uint64_t copy_cycles;
    uint64_t clean_cycles;
} FreescopeLvglFlushStats;

/* The implementation is compiled when LVGL 9.3 headers are available. */
void freescope_lvgl_port_init(FreescopeLvglPort *port);
uint32_t freescope_lvgl_tick_ms(void);
void freescope_lvgl_port_reset_stats(void);
void freescope_lvgl_port_get_stats(FreescopeLvglFlushStats *stats);

#endif
