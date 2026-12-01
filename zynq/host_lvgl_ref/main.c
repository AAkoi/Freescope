#include "c3_benchmark.h"
#include "lvgl_scope_scene.h"
#include "lvgl_port.h"

#include "lvgl.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef FREESCOPE_DEFAULT_RGB565
#define FREESCOPE_DEFAULT_RGB565 0
#endif

#define SAMPLE_X 2060u
#define SAMPLE_Y 1035u

static const char *const phase_names[FREESCOPE_SCOPE_PHASE_COUNT] = {
    "live_waveform", "menu_interact", "idle_clock"
};

static int emit_expected_header(const char *path, const uint32_t *crc_values)
{
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        fprintf(stderr, "cannot write expected CRC header: %s\n", path);
        return 0;
    }
    fprintf(file, "#ifndef FREESCOPE_C3_EXPECTED_CRC_H\n#define FREESCOPE_C3_EXPECTED_CRC_H\n\n");
    fprintf(file, "#define FREESCOPE_C3_EXPECTED_PIXEL_FORMAT %uU\n", FREESCOPE_DEFAULT_RGB565);
    fprintf(file, "static const uint32_t freescope_c3_expected_crc[%u] = {\n", FREESCOPE_SCOPE_PHASE_COUNT);
    for (uint32_t index = 0u; index < FREESCOPE_SCOPE_PHASE_COUNT; ++index) {
        fprintf(file, "    0x%08" PRIx32 "u%s\n", crc_values[index],
                index + 1u == FREESCOPE_SCOPE_PHASE_COUNT ? "" : ",");
    }
    fprintf(file, "};\n\n#endif\n");
    return fclose(file) == 0;
}

int main(int argc, char **argv)
{
    if (argc != 3 || strcmp(argv[1], "--emit-header") != 0) {
        fprintf(stderr, "usage: host_lvgl_ref.exe --emit-header <expected_crc_c3.h>\n");
        return 2;
    }

    const uint32_t bytes_per_pixel = FREESCOPE_DEFAULT_RGB565 != 0 ? 2u : 4u;
    const uint32_t framebuffer_size = FREESCOPE_SCOPE_WIDTH * FREESCOPE_SCOPE_HEIGHT * bytes_per_pixel;
    uint8_t *framebuffer = (uint8_t *)calloc(1u, framebuffer_size);
    if (framebuffer == NULL) {
        fprintf(stderr, "cannot allocate host framebuffer (%u bytes)\n", framebuffer_size);
        return 2;
    }

    FreescopeLvglPort port = {
        .framebuffer = framebuffer,
        .stride_bytes = FREESCOPE_SCOPE_WIDTH * bytes_per_pixel,
        .width = FREESCOPE_SCOPE_WIDTH,
        .height = FREESCOPE_SCOPE_HEIGHT,
        .rgb565 = FREESCOPE_DEFAULT_RGB565
    };
    FreescopeScopeScene scene;
    uint32_t crc_values[FREESCOPE_SCOPE_PHASE_COUNT] = {0u};
    freescope_lvgl_port_init(&port);
    freescope_scope_scene_create(&scene, FREESCOPE_DEFAULT_RGB565);
    freescope_scope_scene_prime(&scene);

    for (uint32_t phase = 0u; phase < FREESCOPE_SCOPE_PHASE_COUNT; ++phase) {
        if (phase == FREESCOPE_SCOPE_IDLE_CLOCK) {
            freescope_scope_scene_prepare_idle(&scene);
        }
        freescope_lvgl_port_reset_stats();
        FreescopeC3FrameSample samples[FREESCOPE_SCOPE_FRAMES_PER_PHASE];
        uint32_t active_frames = 0u;
        for (uint32_t frame = 0u; frame < FREESCOPE_SCOPE_FRAMES_PER_PHASE; ++frame) {
            samples[frame] = freescope_c3_render_frame(&scene, (FreescopeScopePhase)phase, frame);
            freescope_c3_finish_frame(&samples[frame]);
            if (samples[frame].dirty_pixels != 0u) {
                active_frames++;
            }
        }
        crc_values[phase] = freescope_scope_crc32(framebuffer, framebuffer_size);
        FreescopeLvglFlushStats flush_stats;
        freescope_lvgl_port_get_stats(&flush_stats);
        lv_mem_monitor_t monitor;
        lv_mem_monitor(&monitor);
        uint32_t pixel = 0u;
        if (bytes_per_pixel == 4u) {
            memcpy(&pixel, framebuffer + (size_t)SAMPLE_Y * port.stride_bytes + (size_t)SAMPLE_X * 4u, 4u);
        }
        else {
            uint16_t pixel16;
            memcpy(&pixel16, framebuffer + (size_t)SAMPLE_Y * port.stride_bytes + (size_t)SAMPLE_X * 2u, 2u);
            pixel = pixel16;
        }
        printf("C3_REF format=%s phase=%s crc32=0x%08" PRIx32
               " sample_x=%u sample_y=%u sample=0x%08" PRIx32
               " active_frames=%u zero_flush_frames=%u flush_calls=%u dirty_pixels=%" PRIu64
               " cache_lines=%" PRIu64 " lvgl_peak=%zu lvgl_frag_pct=%u\n",
               FREESCOPE_DEFAULT_RGB565 != 0 ? "RGB565" : "XRGB8888",
               phase_names[phase], crc_values[phase], SAMPLE_X, SAMPLE_Y, pixel,
               active_frames, FREESCOPE_SCOPE_FRAMES_PER_PHASE - active_frames,
               flush_stats.flush_calls, flush_stats.dirty_pixels, flush_stats.cache_lines,
               monitor.max_used, monitor.frag_pct);
    }

    int result = emit_expected_header(argv[2], crc_values) ? 0 : 2;
    free(framebuffer);
    return result;
}
