#ifndef FREESCOPE_FREERTOS_PORT_H
#define FREESCOPE_FREERTOS_PORT_H

#include "c3_results.h"
#include "FreeRTOS.h"
#include "task.h"

#include <stdint.h>

typedef struct {
    uint32_t tick_isr_count;
    uint64_t tick_isr_cycles;
    uint32_t tick_isr_max_cycles;
    uint32_t notification_count;
    uint64_t notification_cycles;
    uint32_t notification_max_cycles;
    uint32_t context_switch_count;
    uint64_t context_switch_cycles;
    uint32_t context_switch_max_cycles;
} FreescopeRtosMetrics;

int freescope_rtos_start(void (*render_task)(void *), void *parameter, uint32_t acquisition_enabled);
void freescope_rtos_wait_acquisition_notification(void);
void freescope_rtos_read_metrics(volatile FreescopeC3Results *results);
void freescope_rtos_stop_interrupts(void);
void freescope_rtos_acquisition_task(void *parameter);
void vApplicationGetIdleTaskMemory(StaticTask_t **task_buffer, StackType_t **stack_buffer,
                                   uint32_t *stack_size);
void vApplicationMallocFailedHook(void);
void vApplicationStackOverflowHook(TaskHandle_t task, char *task_name);

#endif
