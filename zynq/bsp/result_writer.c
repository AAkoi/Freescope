#include "result_writer.h"

void freescope_results_reset(FreescopeResults *results, FreescopePixelFormat format, uint32_t frames)
{
    unsigned char *bytes = (unsigned char *)results;
    for (unsigned int index = 0; index < sizeof(*results); ++index) {
        bytes[index] = 0;
    }
    results->magic = FREESCOPE_RESULT_MAGIC;
    results->version = FREESCOPE_RESULT_VERSION;
    results->status = 1u;
    results->pixel_format = (uint32_t)format;
    results->width = FREESCOPE_WIDTH;
    results->height = FREESCOPE_HEIGHT;
    results->timer_hz = 333333343u;
    results->frames_per_scene = frames;
    results->scene_count = FREESCOPE_SCENE_COUNT;
}

void freescope_results_store(volatile FreescopeResults *results)
{
    __asm__ volatile("dsb sy" ::: "memory");
    results->status = 0u;
    __asm__ volatile("dsb sy" ::: "memory");
}
