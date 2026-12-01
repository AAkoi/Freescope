#ifndef FREESCOPE_C3_RESULTS_H
#define FREESCOPE_C3_RESULTS_H

#include <stdint.h>

#define FREESCOPE_C3_RESULT_MAGIC 0x334C5643u
#define FREESCOPE_C3_RESULT_VERSION 1u
#define FREESCOPE_C3_RESULT_ADDRESS 0x00020000u
#define FREESCOPE_C3_TIMER_HZ 333333343u

typedef struct {
    uint32_t frames;
    uint32_t active_frames;
    uint32_t zero_flush_frames;
    uint32_t crc32;
    uint32_t crc_pass;
    uint32_t flush_calls;
    uint32_t dirty_pixels;
    uint32_t cache_lines;
    uint32_t mean_update_cycles;
    uint32_t min_update_cycles;
    uint32_t max_update_cycles;
    uint32_t p95_update_cycles;
    uint32_t mean_render_cycles;
    uint32_t min_render_cycles;
    uint32_t max_render_cycles;
    uint32_t p95_render_cycles;
    uint32_t mean_copy_cycles;
    uint32_t min_copy_cycles;
    uint32_t max_copy_cycles;
    uint32_t p95_copy_cycles;
    uint32_t mean_clean_cycles;
    uint32_t min_clean_cycles;
    uint32_t max_clean_cycles;
    uint32_t p95_clean_cycles;
    uint32_t mean_total_cycles;
    uint32_t min_total_cycles;
    uint32_t max_total_cycles;
    uint32_t p95_total_cycles;
    uint32_t mean_update_us;
    uint32_t mean_render_us;
    uint32_t mean_copy_us;
    uint32_t mean_clean_us;
    uint32_t mean_total_us;
    uint32_t p95_total_us;
    uint32_t headless_framebuffer_fps_milli;
    uint32_t active_frames_within_60fps_pct;
    uint32_t active_frames_within_30fps_pct;
    uint32_t lvgl_peak_used_bytes;
    uint32_t lvgl_max_fragmentation_pct;
} FreescopeC3PhaseResult;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t status;
    uint32_t pixel_format;
    uint32_t width;
    uint32_t height;
    uint32_t timer_hz;
    uint32_t total_frames;
    uint32_t phase_count;
    uint32_t execution_model;
    uint32_t acquisition_load;
    uint32_t scheduler_started;
    uint32_t render_task_started;
    uint32_t exception_code;
    FreescopeC3PhaseResult phases[3];
    uint32_t tick_isr_count;
    uint32_t tick_isr_mean_cycles;
    uint32_t tick_isr_max_cycles;
    uint32_t tick_isr_mean_us;
    uint32_t notification_count;
    uint32_t notification_mean_cycles;
    uint32_t notification_max_cycles;
    uint32_t notification_mean_us;
    uint32_t context_switch_count;
    uint32_t context_switch_mean_cycles;
    uint32_t context_switch_max_cycles;
    uint32_t context_switch_mean_us;
    uint32_t render_stack_free_bytes;
    uint32_t render_stack_used_bytes;
    uint32_t acquisition_stack_free_bytes;
    uint32_t acquisition_stack_used_bytes;
    uint32_t freertos_heap_total_bytes;
    uint32_t freertos_heap_peak_used_bytes;
    uint32_t gic_distributor_control;
    uint32_t gic_cpu_interface_control;
    uint32_t private_timer_control;
    uint32_t global_timer_control;
} FreescopeC3Results;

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
} FreescopeC3HardwareSnapshot;

#define FREESCOPE_C3_HARDWARE_SNAPSHOT_ADDRESS \
    (FREESCOPE_C3_RESULT_ADDRESS + (uint32_t)sizeof(FreescopeC3Results))

#endif
