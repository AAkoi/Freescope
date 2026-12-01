#include "c3_results.h"
#include "c3_benchmark.h"
#include "expected_crc_c3.h"
#include "lvgl_scope_scene.h"
#include "lvgl_port.h"

#include "cache.h"
#include "timer.h"

#include "lvgl.h"

#if defined(C3_EXECUTION_MODEL_FREERTOS)
#include "freertos_port.h"
#include "FreeRTOS.h"
#include "task.h"
#endif

#include <stdint.h>

#ifndef FREESCOPE_DEFAULT_RGB565
#define FREESCOPE_DEFAULT_RGB565 0
#endif

#ifndef C3_ACQ_LOAD
#define C3_ACQ_LOAD 0
#endif

#define FREESCOPE_FRAMEBUFFER_ADDRESS 0x10000000u
#define FREESCOPE_SCU_CONTROL_ADDRESS 0xF8F00000u
#define FREESCOPE_PL310_CONTROL_ADDRESS 0xF8F02100u
#define FREESCOPE_PL310_AUXILIARY_ADDRESS 0xF8F02104u
#define FREESCOPE_PL310_TAG_RAM_ADDRESS 0xF8F02108u
#define FREESCOPE_PL310_DATA_RAM_ADDRESS 0xF8F0210Cu

static FreescopeScopeScene scope_scene;
volatile FreescopeC3Results *benchmark_results;
static uint8_t *framebuffer;
static uint32_t bytes_per_pixel;
static uint32_t framebuffer_size;

static void reset_results(void)
{
    uint32_t *words = (uint32_t *)benchmark_results;
    for (uint32_t index = 0u; index < sizeof(*benchmark_results) / sizeof(uint32_t); ++index) {
        words[index] = 0u;
    }
    benchmark_results->magic = FREESCOPE_C3_RESULT_MAGIC;
    benchmark_results->version = FREESCOPE_C3_RESULT_VERSION;
    benchmark_results->pixel_format = FREESCOPE_DEFAULT_RGB565 != 0 ? 1u : 0u;
    benchmark_results->width = FREESCOPE_SCOPE_WIDTH;
    benchmark_results->height = FREESCOPE_SCOPE_HEIGHT;
    benchmark_results->timer_hz = FREESCOPE_C3_TIMER_HZ;
    benchmark_results->total_frames = FREESCOPE_SCOPE_FRAME_COUNT;
    benchmark_results->phase_count = FREESCOPE_SCOPE_PHASE_COUNT;
#if defined(C3_EXECUTION_MODEL_FREERTOS)
    benchmark_results->execution_model = 1u;
#else
    benchmark_results->execution_model = 0u;
#endif
    benchmark_results->acquisition_load = C3_ACQ_LOAD;
}

static uint32_t framebuffer_crc32(void)
{
    freescope_cache_invalidate_range(framebuffer, framebuffer_size);
    return freescope_scope_crc32(framebuffer, framebuffer_size);
}

static void run_one_phase(uint32_t phase)
{
    if (phase == FREESCOPE_SCOPE_IDLE_CLOCK) {
        freescope_scope_scene_prepare_idle(&scope_scene);
    }
    freescope_lvgl_port_reset_stats();

    FreescopeC3FrameSample samples[FREESCOPE_SCOPE_FRAMES_PER_PHASE];
    for (uint32_t frame = 0u; frame < FREESCOPE_SCOPE_FRAMES_PER_PHASE; ++frame) {
#if defined(C3_EXECUTION_MODEL_FREERTOS) && C3_ACQ_LOAD
        freescope_rtos_wait_acquisition_notification();
#endif
        samples[frame] = freescope_c3_render_frame(&scope_scene, (FreescopeScopePhase)phase, frame);
#if defined(C3_EXECUTION_MODEL_FREERTOS)
        taskYIELD();
#endif
        freescope_c3_finish_frame(&samples[frame]);
    }

    uint32_t expected_crc = freescope_c3_expected_crc[phase];
    uint32_t actual_crc = framebuffer_crc32();
    lv_mem_monitor_t monitor;
    lv_mem_monitor(&monitor);
    FreescopeC3PhaseResult phase_result;
    freescope_c3_summarize_phase(&phase_result, samples, actual_crc, expected_crc,
                                  (uint32_t)monitor.max_used, monitor.frag_pct,
                                  FREESCOPE_C3_TIMER_HZ);
    volatile uint32_t *phase_output = (volatile uint32_t *)&benchmark_results->phases[phase];
    const uint32_t *phase_input = (const uint32_t *)&phase_result;
    for (uint32_t index = 0u; index < sizeof(phase_result) / sizeof(uint32_t); ++index) {
        phase_output[index] = phase_input[index];
    }
}

static void save_hardware_snapshot(void)
{
    FreescopeC3HardwareSnapshot *snapshot = (FreescopeC3HardwareSnapshot *)
        FREESCOPE_C3_HARDWARE_SNAPSHOT_ADDRESS;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(snapshot->sctlr));
    __asm__ volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(snapshot->ttbr0));
    __asm__ volatile("mrc p15, 0, %0, c3, c0, 0" : "=r"(snapshot->domain_access));
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(snapshot->actlr));
    snapshot->scu_control = *(volatile uint32_t *)FREESCOPE_SCU_CONTROL_ADDRESS;
    snapshot->l2_control = *(volatile uint32_t *)FREESCOPE_PL310_CONTROL_ADDRESS;
    snapshot->l2_auxiliary = *(volatile uint32_t *)FREESCOPE_PL310_AUXILIARY_ADDRESS;
    snapshot->l2_tag_ram = *(volatile uint32_t *)FREESCOPE_PL310_TAG_RAM_ADDRESS;
    snapshot->l2_data_ram = *(volatile uint32_t *)FREESCOPE_PL310_DATA_RAM_ADDRESS;
    freescope_cache_clean_range(snapshot, sizeof(*snapshot));
}

static void finish_hardware_run(void)
{
    if (benchmark_results->status == 0u) {
        benchmark_results->status = 1u;
    }
    save_hardware_snapshot();
    freescope_cache_clean_range((const void *)(uintptr_t)benchmark_results, sizeof(*benchmark_results));
#if defined(C3_EXECUTION_MODEL_FREERTOS)
    freescope_rtos_stop_interrupts();
#else
    __asm__ volatile("cpsid if" ::: "memory");
#endif
    freescope_timer_stop();
    benchmark_results->gic_distributor_control = *(volatile uint32_t *)0xF8F01000u;
    benchmark_results->gic_cpu_interface_control = *(volatile uint32_t *)0xF8F00100u;
    benchmark_results->private_timer_control = *(volatile uint32_t *)0xF8F00608u;
    benchmark_results->global_timer_control = *(volatile uint32_t *)0xF8F00208u;
    freescope_cache_clean_range((const void *)(uintptr_t)benchmark_results, sizeof(*benchmark_results));
    __asm__ volatile("dsb sy\n\tbkpt #0" ::: "memory");

    freescope_cache_disable();
    FreescopeC3HardwareSnapshot *snapshot = (FreescopeC3HardwareSnapshot *)
        FREESCOPE_C3_HARDWARE_SNAPSHOT_ADDRESS;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(snapshot->final_sctlr));
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(snapshot->final_actlr));
    snapshot->final_scu_control = *(volatile uint32_t *)FREESCOPE_SCU_CONTROL_ADDRESS;
    snapshot->final_l2_control = *(volatile uint32_t *)FREESCOPE_PL310_CONTROL_ADDRESS;
    __asm__ volatile("dsb sy\n\tbkpt #1" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe");
    }
}

static void run_scope_benchmark(void *parameter)
{
    (void)parameter;
#if defined(C3_EXECUTION_MODEL_FREERTOS)
    benchmark_results->render_task_started = 1u;
#endif
    for (uint32_t phase = 0u; phase < FREESCOPE_SCOPE_PHASE_COUNT; ++phase) {
        benchmark_results->exception_code = 0x100u + phase;
        run_one_phase(phase);
    }
#if defined(C3_EXECUTION_MODEL_FREERTOS)
    freescope_rtos_read_metrics(benchmark_results);
#endif
    finish_hardware_run();
}

int main(void)
{
    bytes_per_pixel = FREESCOPE_DEFAULT_RGB565 != 0 ? 2u : 4u;
    framebuffer_size = FREESCOPE_SCOPE_WIDTH * FREESCOPE_SCOPE_HEIGHT * bytes_per_pixel;
    framebuffer = (uint8_t *)FREESCOPE_FRAMEBUFFER_ADDRESS;
    benchmark_results = (volatile FreescopeC3Results *)FREESCOPE_C3_RESULT_ADDRESS;

    freescope_timer_init();
    freescope_cache_enable();
    reset_results();

    FreescopeLvglPort port = {
        .framebuffer = framebuffer,
        .stride_bytes = FREESCOPE_SCOPE_WIDTH * bytes_per_pixel,
        .width = FREESCOPE_SCOPE_WIDTH,
        .height = FREESCOPE_SCOPE_HEIGHT,
        .rgb565 = FREESCOPE_DEFAULT_RGB565
    };
    freescope_lvgl_port_init(&port);
    freescope_scope_scene_create(&scope_scene, FREESCOPE_DEFAULT_RGB565);
    freescope_scope_scene_prime(&scope_scene);

#if defined(C3_EXECUTION_MODEL_FREERTOS)
    benchmark_results->scheduler_started = 1u;
    if (freescope_rtos_start(run_scope_benchmark, NULL, C3_ACQ_LOAD) == 0) {
        benchmark_results->exception_code = 0xdead0001u;
        benchmark_results->status = 2u;
        finish_hardware_run();
    }
#else
    run_scope_benchmark(NULL);
#endif
    return 0;
}
