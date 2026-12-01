#ifndef FREESCOPE_C4_RESULTS_H
#define FREESCOPE_C4_RESULTS_H

#include <stdint.h>

#define FREESCOPE_C4_RESULT_MAGIC 0x344C5643u
#define FREESCOPE_C4_RESULT_VERSION 1u
#define FREESCOPE_C4_RESULT_ADDRESS 0x00020000u
#define FREESCOPE_C4_HARDWARE_SNAPSHOT_ADDRESS 0x00020400u
#define FREESCOPE_C4_WIDTH 2160u
#define FREESCOPE_C4_HEIGHT 1080u
#define FREESCOPE_C4_FRAME_COUNT 36u
#define FREESCOPE_C4_PHASE_COUNT 3u
#define FREESCOPE_C4_PHASE_FRAMES 12u
#define FREESCOPE_C4_FRAMEBUFFER_ADDRESS 0x10000000u
#define FREESCOPE_C4_FRAMEBUFFER_BYTES 4665600u

typedef struct {
    uint32_t frames;
    uint32_t crc32;
    uint32_t crc_pass;
    uint32_t mean_adc_sim_us;
    uint32_t mean_model_update_us;
    uint32_t mean_ui_update_us;
    uint32_t mean_render_us;
    uint32_t mean_flush_clean_us;
    uint32_t mean_total_us;
    uint32_t p95_total_us;
    uint32_t max_total_us;
    uint32_t headless_ddr_fps_milli;
    uint32_t within_60fps_pct;
    uint32_t within_30fps_pct;
    uint32_t steady_heap_allocations;
    uint32_t drawn_pixels;
    uint32_t restored_pixels;
    uint32_t cache_lines;
    uint32_t cache_clean_ranges;
    uint32_t update_mean_us;
    uint32_t update_min_us;
    uint32_t update_max_us;
    uint32_t update_p95_us;
    uint32_t render_mean_us;
    uint32_t render_min_us;
    uint32_t render_max_us;
    uint32_t render_p95_us;
    uint32_t copy_mean_us;
    uint32_t copy_min_us;
    uint32_t copy_max_us;
    uint32_t copy_p95_us;
    uint32_t clean_mean_us;
    uint32_t clean_min_us;
    uint32_t clean_max_us;
    uint32_t clean_p95_us;
    uint32_t adc_sim_mean_us;
    uint32_t adc_sim_min_us;
    uint32_t adc_sim_max_us;
    uint32_t adc_sim_p95_us;
    uint32_t total_mean_us;
    uint32_t total_min_us;
    uint32_t total_max_us;
    uint32_t total_p95_us;
} FreescopeC4PhaseResult;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t status;
    uint32_t experiment_id;
    uint32_t width;
    uint32_t height;
    uint32_t timer_hz;
    uint32_t total_frames;
    uint32_t phase_count;
    uint32_t adc_mode;
    uint32_t regime;
    uint32_t aggregate_sample_rate_mhz;
    uint32_t model_size_bytes;
    uint32_t steady_heap_allocations;
    uint32_t freertos_heap_total_bytes;
    uint32_t freertos_heap_peak_used_bytes;
    uint32_t tick_isr_count;
    uint32_t context_switch_count;
    uint32_t render_stack_used_bytes;
    uint32_t acquisition_stack_used_bytes;
    uint32_t framebuffer_crc32;
    uint32_t background_address;
    FreescopeC4PhaseResult phases[FREESCOPE_C4_PHASE_COUNT];
    uint32_t gic_distributor_control;
    uint32_t gic_cpu_interface_control;
    uint32_t private_timer_control;
    uint32_t global_timer_control;
    uint32_t flush_calls[FREESCOPE_C4_PHASE_COUNT];
    uint32_t flush_pixels[FREESCOPE_C4_PHASE_COUNT];
    uint32_t background_copies[FREESCOPE_C4_PHASE_COUNT];
    uint32_t waveform_frames[FREESCOPE_C4_PHASE_COUNT];
} FreescopeC4Results;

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
} FreescopeC4HardwareSnapshot;

#endif
