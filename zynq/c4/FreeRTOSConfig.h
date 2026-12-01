#ifndef FREESCOPE_C4_FREERTOS_CONFIG_H
#define FREESCOPE_C4_FREERTOS_CONFIG_H

#include <stdint.h>

void freescope_c4_setup_tick_interrupt(void);
void freescope_c4_clear_tick_interrupt(void);
void freescope_c4_trace_switched_out(void);
void freescope_c4_trace_switched_in(void);

#define configUSE_PREEMPTION 1
#define configUSE_IDLE_HOOK 0
#define configUSE_TICK_HOOK 0
#define configUSE_PORT_OPTIMISED_TASK_SELECTION 0
#define configUSE_TICKLESS_IDLE 0
#define configCPU_CLOCK_HZ 666666686u
#define configTICK_RATE_HZ 1000u
#define configMAX_PRIORITIES 5u
#define configMINIMAL_STACK_SIZE 512u
#define configTASK_RETURN_ADDRESS prvTaskExitError
#define configTOTAL_HEAP_SIZE (16u * 1024u * 1024u)
#define configMAX_TASK_NAME_LEN 16
#define configUSE_16_BIT_TICKS 0
#define configIDLE_SHOULD_YIELD 1
#define configUSE_TASK_NOTIFICATIONS 1
#define configUSE_MUTEXES 0
#define configUSE_RECURSIVE_MUTEXES 0
#define configUSE_COUNTING_SEMAPHORES 0
#define configUSE_TIMERS 0
#define configSUPPORT_STATIC_ALLOCATION 1
#define configSUPPORT_DYNAMIC_ALLOCATION 1
#define configUSE_MALLOC_FAILED_HOOK 1
#define configCHECK_FOR_STACK_OVERFLOW 2
#define configUSE_TRACE_FACILITY 1
#define configGENERATE_RUN_TIME_STATS 0
#define configUSE_STATS_FORMATTING_FUNCTIONS 0
#define configUSE_TASK_FPU_SUPPORT 2
#define configASSERT(condition) do { if ((condition) == 0) { taskDISABLE_INTERRUPTS(); for (;;) { __asm__ volatile("wfe"); } } } while (0)

#define configINTERRUPT_CONTROLLER_BASE_ADDRESS 0xF8F01000u
#define configINTERRUPT_CONTROLLER_CPU_INTERFACE_OFFSET (-0x00000F00u)
#define configUNIQUE_INTERRUPT_PRIORITIES 32
#define configMAX_API_CALL_INTERRUPT_PRIORITY 18
#define configSETUP_TICK_INTERRUPT() freescope_c4_setup_tick_interrupt()
#define configCLEAR_TICK_INTERRUPT() freescope_c4_clear_tick_interrupt()
#define traceTASK_SWITCHED_OUT() freescope_c4_trace_switched_out()
#define traceTASK_SWITCHED_IN() freescope_c4_trace_switched_in()

#define INCLUDE_vTaskDelay 1
#define INCLUDE_vTaskDelayUntil 1
#define INCLUDE_vTaskDelete 1
#define INCLUDE_uxTaskGetStackHighWaterMark 1
#define INCLUDE_xTaskGetSchedulerState 1
#define INCLUDE_xTaskGetCurrentTaskHandle 1
#define INCLUDE_xTaskGetIdleTaskHandle 1
#define INCLUDE_xTaskGetTickCount 1

#endif
