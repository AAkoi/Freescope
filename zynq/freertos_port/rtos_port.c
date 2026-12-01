#include "freertos_port.h"

#include "FreeRTOS.h"
#include "task.h"
#include "timer.h"

#include <stdint.h>

#define GIC_DISTRIBUTOR 0xF8F01000u
#define GIC_CPU_INTERFACE 0xF8F00100u
#define GICD_CONTROL (GIC_DISTRIBUTOR + 0x000u)
#define GICD_ENABLE_SET_0 (GIC_DISTRIBUTOR + 0x100u)
#define GICD_ENABLE_CLEAR_0 (GIC_DISTRIBUTOR + 0x180u)
#define GICD_PRIORITY_29 (GIC_DISTRIBUTOR + 0x400u + 29u)
#define GICC_CONTROL (GIC_CPU_INTERFACE + 0x000u)
#define GICC_PRIORITY_MASK (GIC_CPU_INTERFACE + 0x004u)
#define GICC_BINARY_POINT (GIC_CPU_INTERFACE + 0x008u)
#define PRIVATE_TIMER_BASE 0xF8F00600u
#define PRIVATE_TIMER_LOAD (PRIVATE_TIMER_BASE + 0x000u)
#define PRIVATE_TIMER_CONTROL (PRIVATE_TIMER_BASE + 0x008u)
#define PRIVATE_TIMER_INTERRUPT_STATUS (PRIVATE_TIMER_BASE + 0x00Cu)
#define PRIVATE_TIMER_INTERRUPT_ID 29u
#define ACQUISITION_TASK_STACK_WORDS 2048u
#define RENDER_TASK_STACK_WORDS 16384u

static TaskHandle_t render_task_handle;
static TaskHandle_t acquisition_task_handle;
static volatile uint64_t tick_cycles_total;
static volatile uint32_t tick_count;
static volatile uint32_t tick_cycles_max;
static volatile uint64_t notification_cycles_total;
static volatile uint32_t notification_count;
static volatile uint32_t notification_cycles_max;
static volatile uint64_t context_switch_cycles_total;
static volatile uint32_t context_switch_count;
static volatile uint32_t context_switch_cycles_max;
static uint64_t context_switch_start;
static volatile uint64_t notification_send_cycles;
static volatile uint32_t dsp_checksum;
static int16_t acquisition_input[2048];
static volatile int16_t acquisition_envelope_min[64];
static volatile int16_t acquisition_envelope_max[64];
static StaticTask_t idle_task_tcb;
static StackType_t idle_task_stack[configMINIMAL_STACK_SIZE];
volatile uint32_t UndefinedExceptionAddr;
volatile uint32_t DataAbortAddr;
volatile uint32_t PrefetchAbortAddr;
extern volatile FreescopeC3Results *benchmark_results;

extern void FreeRTOS_Tick_Handler(void);
extern void vPortInstallFreeRTOSVectorTable(void);

static void stop_after_exception(void)
{
    __asm__ volatile("cpsid if" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe");
    }
}

void FIQInterrupt(void)
{
    benchmark_results->exception_code = 0x501u;
    *(volatile uint32_t *)0x00020034u = 0x501u;
    stop_after_exception();
}

void UndefinedException(void)
{
    benchmark_results->exception_code = 0x502u;
    *(volatile uint32_t *)0x00020034u = 0x502u;
    *(volatile uint32_t *)0x00020038u = UndefinedExceptionAddr;
    stop_after_exception();
}

void DataAbortInterrupt(void)
{
    benchmark_results->exception_code = 0x503u;
    *(volatile uint32_t *)0x00020034u = 0x503u;
    *(volatile uint32_t *)0x00020038u = DataAbortAddr;
    stop_after_exception();
}

void PrefetchAbortInterrupt(void)
{
    benchmark_results->exception_code = 0x504u;
    *(volatile uint32_t *)0x00020034u = 0x504u;
    *(volatile uint32_t *)0x00020038u = PrefetchAbortAddr;
    stop_after_exception();
}

void vApplicationGetIdleTaskMemory(StaticTask_t **task_buffer, StackType_t **stack_buffer,
                                   uint32_t *stack_size)
{
    *task_buffer = &idle_task_tcb;
    *stack_buffer = idle_task_stack;
    *stack_size = configMINIMAL_STACK_SIZE;
}

void vApplicationMallocFailedHook(void)
{
    __asm__ volatile("cpsid if" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe");
    }
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *task_name)
{
    (void)task;
    (void)task_name;
    __asm__ volatile("cpsid if" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe");
    }
}

static inline void write_register(uint32_t address, uint32_t value)
{
    *(volatile uint32_t *)(uintptr_t)address = value;
}

static inline uint32_t read_register(uint32_t address)
{
    return *(volatile uint32_t *)(uintptr_t)address;
}

static uint32_t cycles_to_us(uint32_t cycles)
{
    return (uint32_t)(((uint64_t)cycles * 1000000ull + FREESCOPE_C3_TIMER_HZ / 2u) /
                      FREESCOPE_C3_TIMER_HZ);
}

void freescope_rtos_setup_tick_interrupt(void)
{
    benchmark_results->exception_code = 0x400u;
    write_register(GICD_CONTROL, 0u);
    write_register(GICC_CONTROL, 0u);
    write_register(GICD_ENABLE_CLEAR_0, 0xffffffffu);
    *(volatile uint8_t *)(uintptr_t)GICD_PRIORITY_29 = 0xf0u;
    write_register(GICC_BINARY_POINT, 2u);
    write_register(GICC_PRIORITY_MASK, 0xffu);
    write_register(PRIVATE_TIMER_CONTROL, 0u);
    write_register(PRIVATE_TIMER_INTERRUPT_STATUS, 1u);
    write_register(PRIVATE_TIMER_LOAD, FREESCOPE_C3_TIMER_HZ / configTICK_RATE_HZ - 1u);
    write_register(GICD_ENABLE_SET_0, 1u << PRIVATE_TIMER_INTERRUPT_ID);
    write_register(GICC_CONTROL, 1u);
    write_register(GICD_CONTROL, 1u);
    write_register(PRIVATE_TIMER_CONTROL, 0x7u);
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
    benchmark_results->exception_code = 0x401u;
}

void freescope_rtos_clear_tick_interrupt(void)
{
    write_register(PRIVATE_TIMER_INTERRUPT_STATUS, 1u);
}

void vApplicationFPUSafeIRQHandler(uint32_t interrupt_acknowledge)
{
    uint32_t interrupt_id = interrupt_acknowledge & 0x3ffu;
    if (interrupt_id == PRIVATE_TIMER_INTERRUPT_ID) {
        uint64_t start = freescope_timer_cycles();
        FreeRTOS_Tick_Handler();
        uint32_t elapsed = (uint32_t)(freescope_timer_cycles() - start);
        tick_cycles_total += elapsed;
        tick_count++;
        if (elapsed > tick_cycles_max) {
            tick_cycles_max = elapsed;
        }
    }
}

void freescope_rtos_trace_switched_out(void)
{
    context_switch_start = freescope_timer_cycles();
}

void freescope_rtos_trace_switched_in(void)
{
    if (context_switch_start != 0u) {
        uint32_t elapsed = (uint32_t)(freescope_timer_cycles() - context_switch_start);
        context_switch_cycles_total += elapsed;
        context_switch_count++;
        if (elapsed > context_switch_cycles_max) {
            context_switch_cycles_max = elapsed;
        }
    }
    context_switch_start = 0u;
}

int freescope_rtos_start(void (*render_task)(void *), void *parameter, uint32_t acquisition_enabled)
{
    benchmark_results->exception_code = 0x300u;
    BaseType_t result = xTaskCreate(render_task, "LVGL", RENDER_TASK_STACK_WORDS, parameter,
                                    tskIDLE_PRIORITY + 2u, &render_task_handle);
    if (result != pdPASS) {
        return 0;
    }
    if (acquisition_enabled != 0u) {
        result = xTaskCreate(freescope_rtos_acquisition_task, "AcqDSP", ACQUISITION_TASK_STACK_WORDS,
                             NULL, tskIDLE_PRIORITY + 3u, &acquisition_task_handle);
        if (result != pdPASS) {
            return 0;
        }
    }
    benchmark_results->exception_code = 0x301u;
    vPortInstallFreeRTOSVectorTable();
    benchmark_results->exception_code = 0x302u;
    vTaskStartScheduler();
    return 0;
}

void freescope_rtos_wait_acquisition_notification(void)
{
    (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    uint32_t elapsed = (uint32_t)(freescope_timer_cycles() - notification_send_cycles);
    notification_cycles_total += elapsed;
    notification_count++;
    if (elapsed > notification_cycles_max) {
        notification_cycles_max = elapsed;
    }
}

void freescope_rtos_read_metrics(volatile FreescopeC3Results *results)
{
    results->tick_isr_count = tick_count;
    results->tick_isr_mean_cycles = tick_count == 0u ? 0u : (uint32_t)(tick_cycles_total / tick_count);
    results->tick_isr_max_cycles = tick_cycles_max;
    results->tick_isr_mean_us = cycles_to_us(results->tick_isr_mean_cycles);
    results->notification_count = notification_count;
    results->notification_mean_cycles = notification_count == 0u ? 0u :
        (uint32_t)(notification_cycles_total / notification_count);
    results->notification_max_cycles = notification_cycles_max;
    results->notification_mean_us = cycles_to_us(results->notification_mean_cycles);
    results->context_switch_count = context_switch_count;
    results->context_switch_mean_cycles = context_switch_count == 0u ? 0u :
        (uint32_t)(context_switch_cycles_total / context_switch_count);
    results->context_switch_max_cycles = context_switch_cycles_max;
    results->context_switch_mean_us = cycles_to_us(results->context_switch_mean_cycles);
    results->freertos_heap_total_bytes = configTOTAL_HEAP_SIZE;
    results->freertos_heap_peak_used_bytes = configTOTAL_HEAP_SIZE - xPortGetMinimumEverFreeHeapSize();
    if (render_task_handle != NULL) {
        uint32_t free_words = (uint32_t)uxTaskGetStackHighWaterMark(render_task_handle);
        results->render_stack_free_bytes = free_words * sizeof(StackType_t);
        results->render_stack_used_bytes = (RENDER_TASK_STACK_WORDS - free_words) * sizeof(StackType_t);
    }
    if (acquisition_task_handle != NULL) {
        uint32_t free_words = (uint32_t)uxTaskGetStackHighWaterMark(acquisition_task_handle);
        results->acquisition_stack_free_bytes = free_words * sizeof(StackType_t);
        results->acquisition_stack_used_bytes = (ACQUISITION_TASK_STACK_WORDS - free_words) * sizeof(StackType_t);
    }
}

void freescope_rtos_stop_interrupts(void)
{
    write_register(PRIVATE_TIMER_CONTROL, 0u);
    write_register(GICD_CONTROL, 0u);
    write_register(GICC_CONTROL, 0u);
    __asm__ volatile("dsb sy\n\tcpsid if\n\tisb" ::: "memory");
}

static void run_deterministic_dsp(void)
{
    uint32_t trigger_index = 0u;
    for (uint32_t index = 1u; index < 2048u; ++index) {
        if (acquisition_input[index - 1u] < 0 && acquisition_input[index] >= 0) {
            trigger_index = index;
            break;
        }
    }

    uint32_t checksum = trigger_index;
    for (uint32_t bucket = 0u; bucket < 64u; ++bucket) {
        int16_t minimum = 32767;
        int16_t maximum = -32768;
        for (uint32_t item = 0u; item < 32u; ++item) {
            uint32_t index = (trigger_index + bucket * 32u + item) & 2047u;
            int16_t value = acquisition_input[index];
            if (value < minimum) {
                minimum = value;
            }
            if (value > maximum) {
                maximum = value;
            }
        }
        acquisition_envelope_min[bucket] = minimum;
        acquisition_envelope_max[bucket] = maximum;
        checksum += (uint16_t)minimum + ((uint32_t)(uint16_t)maximum << 1);
    }
    dsp_checksum = checksum;
}

void freescope_rtos_acquisition_task(void *parameter)
{
    (void)parameter;
    for (uint32_t index = 0u; index < 2048u; ++index) {
        acquisition_input[index] = (int16_t)((int32_t)((index * 37u) & 1023u) - 512);
    }
    TickType_t last_wake = xTaskGetTickCount();
    for (;;) {
        (void)xTaskDelayUntil(&last_wake, 1u);
        run_deterministic_dsp();
        notification_send_cycles = freescope_timer_cycles();
        xTaskNotifyGive(render_task_handle);
    }
}
