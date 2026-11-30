#ifndef FREESCOPE_RESULT_WRITER_H
#define FREESCOPE_RESULT_WRITER_H

#include "../app/scene_engine.h"

#include <stdint.h>

#define FREESCOPE_RESULT_MAGIC 0x46534342u
#define FREESCOPE_RESULT_VERSION 1u
#define FREESCOPE_RESULT_ADDRESS 0x00020000u
#define FREESCOPE_RESULT_MAX_SCENES FREESCOPE_SCENE_COUNT

typedef struct {
    uint32_t frames;
    uint32_t reserved;
    uint64_t render_cycles;
    uint64_t flush_cycles;
    uint32_t mean_render_cycles;
    uint32_t min_render_cycles;
    uint32_t max_render_cycles;
    uint32_t p95_render_cycles;
    uint32_t mean_framebuffer_cycles;
    uint32_t min_framebuffer_cycles;
    uint32_t max_framebuffer_cycles;
    uint32_t p95_framebuffer_cycles;
    uint32_t mean_render_us;
    uint32_t min_render_us;
    uint32_t max_render_us;
    uint32_t p95_render_us;
    uint32_t mean_framebuffer_us;
    uint32_t min_framebuffer_us;
    uint32_t max_framebuffer_us;
    uint32_t p95_framebuffer_us;
    uint32_t render_fps_milli;
    uint32_t framebuffer_fps_milli;
    uint32_t crc32;
    uint32_t heap_bytes;
    uint32_t pool_bytes;
    uint32_t crc_pass;
} FreescopeSceneResult;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t status;
    uint32_t pixel_format;
    uint32_t width;
    uint32_t height;
    uint32_t timer_hz;
    uint32_t frames_per_scene;
    uint32_t scene_count;
    uint32_t ps7_init_status;
    FreescopeSceneResult scenes[FREESCOPE_RESULT_MAX_SCENES];
} FreescopeResults;

typedef struct {
    uint32_t sctlr;
    uint32_t ttbr0;
    uint32_t domain_access;
    uint32_t actlr;
    uint32_t scu_control;
    uint32_t l2_control;
    uint32_t l2_auxiliary;
    uint32_t l2_tag_ram;
    uint32_t l2_data_ram;
    uint32_t final_sctlr;
    uint32_t final_actlr;
    uint32_t final_scu_control;
    uint32_t final_l2_control;
} FreescopeHardwareSnapshot;

#define FREESCOPE_HARDWARE_SNAPSHOT_ADDRESS \
    (FREESCOPE_RESULT_ADDRESS + (uint32_t)sizeof(FreescopeResults))

void freescope_results_reset(FreescopeResults *results, FreescopePixelFormat format, uint32_t frames);
void freescope_results_store(volatile FreescopeResults *results);

#endif
