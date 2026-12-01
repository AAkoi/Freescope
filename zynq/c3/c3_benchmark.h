#ifndef FREESCOPE_C3_BENCHMARK_H
#define FREESCOPE_C3_BENCHMARK_H

#include "c3_results.h"
#include "lvgl_scope_scene.h"

#include <stdint.h>

typedef struct {
    uint64_t frame_start_cycles;
    uint32_t update_cycles;
    uint32_t render_cycles;
    uint32_t copy_cycles;
    uint32_t clean_cycles;
    uint32_t total_cycles;
    uint32_t flush_calls;
    uint32_t dirty_pixels;
    uint32_t cache_lines;
} FreescopeC3FrameSample;

FreescopeC3FrameSample freescope_c3_render_frame(FreescopeScopeScene *scene,
                                                  FreescopeScopePhase phase,
                                                  uint32_t frame);
void freescope_c3_finish_frame(FreescopeC3FrameSample *sample);
void freescope_c3_summarize_phase(FreescopeC3PhaseResult *result,
                                  const FreescopeC3FrameSample *samples,
                                  uint32_t phase_crc32, uint32_t expected_crc32,
                                  uint32_t peak_used_bytes, uint32_t max_fragmentation_pct,
                                  uint32_t timer_hz);

#endif
