#include "c4_benchmark.hpp"
#include "capture_pipeline.hpp"
#include "c4_port.hpp"

extern "C" {
#include "FreeRTOS.h"
#include "queue.h"
#include "task.h"
#include "cache.h"
#include "timer.h"
#include "c4_results.h"
}

#include <cstdint>

namespace {

constexpr std::uint32_t kGicDistributor = 0xF8F01000u;
constexpr std::uint32_t kGicCpuInterface = 0xF8F00100u;
constexpr std::uint32_t kPrivateTimer = 0xF8F00600u;
constexpr std::uint32_t kRenderStackWords = 32768u;
constexpr std::uint32_t kAcquisitionStackWords = 8192u;
constexpr std::uint32_t kPixelCount = FREESCOPE_C4_FRAMEBUFFER_BYTES / sizeof(std::uint16_t);
__attribute__((section(".c4_framebuffer_rle"), aligned(32)))
std::uint32_t framebuffer_rle[4U + kPixelCount];
#if defined(FREESCOPE_C4_LIVE_ADC)
constexpr std::uint32_t kLiveQueueCapacity = 2u;
#endif

TaskHandle_t render_task_handle;
TaskHandle_t acquisition_task_handle;
freescope::c4::WorkloadContext* active_workload;
StaticTask_t idle_task_tcb;
StackType_t idle_task_stack[configMINIMAL_STACK_SIZE];
#if defined(FREESCOPE_C4_LIVE_ADC)
StaticQueue_t free_queue_storage;
StaticQueue_t ready_queue_storage;
alignas(8) std::uint8_t ready_queue_bytes[kLiveQueueCapacity * sizeof(freescope::c4::CaptureSlot*)];
alignas(8) std::uint8_t aligned_free_queue_bytes[kLiveQueueCapacity * sizeof(freescope::c4::CaptureSlot*)];
freescope::c4::CaptureSlot live_slots[kLiveQueueCapacity];
QueueHandle_t free_slots_queue;
QueueHandle_t ready_slots_queue;
#endif
volatile std::uint32_t tick_isr_count;
volatile std::uint32_t context_switch_count;
std::uint64_t context_switch_start;
volatile std::uint32_t run_error;
#if defined(FREESCOPE_C4_LIVE_ADC)
std::uint32_t acquisition_stack_used_bytes;
#endif

extern "C" void FreeRTOS_Tick_Handler(void);
extern "C" void vPortInstallFreeRTOSVectorTable(void);

inline void writeRegister(std::uint32_t address, std::uint32_t value)
{
    *reinterpret_cast<volatile std::uint32_t*>(static_cast<std::uintptr_t>(address)) = value;
}

inline std::uint32_t readRegister(std::uint32_t address)
{
    return *reinterpret_cast<volatile std::uint32_t*>(static_cast<std::uintptr_t>(address));
}

void stopOnException()
{
    __asm__ volatile("cpsid if" ::: "memory");
    for(;;) __asm__ volatile("wfe");
}

void copyResultsToOcm()
{
    const auto* source = reinterpret_cast<const std::uint32_t*>(active_workload->results);
    auto* destination = reinterpret_cast<volatile std::uint32_t*>(
        static_cast<std::uintptr_t>(FREESCOPE_C4_RESULT_ADDRESS));
    for(std::size_t index = 0; index < sizeof(FreescopeC4Results) / sizeof(std::uint32_t); ++index) {
        destination[index] = source[index];
    }
}

void saveHardwareSnapshot(bool final)
{
    auto* snapshot = reinterpret_cast<volatile FreescopeC4HardwareSnapshot*>(
        static_cast<std::uintptr_t>(FREESCOPE_C4_HARDWARE_SNAPSHOT_ADDRESS));
    if(!final) {
        __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(snapshot->sctlr));
        __asm__ volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(snapshot->ttbr0));
        __asm__ volatile("mrc p15, 0, %0, c3, c0, 0" : "=r"(snapshot->domain_access));
        __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(snapshot->actlr));
        snapshot->scu_control = readRegister(0xF8F00000u);
        snapshot->l2_control = readRegister(0xF8F02100u);
        snapshot->l2_auxiliary = readRegister(0xF8F02104u);
        snapshot->l2_tag_ram = readRegister(0xF8F02108u);
        snapshot->l2_data_ram = readRegister(0xF8F0210Cu);
    }
    else {
        __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(snapshot->final_sctlr));
        __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(snapshot->final_actlr));
        snapshot->final_scu_control = readRegister(0xF8F00000u);
        snapshot->final_l2_control = readRegister(0xF8F02100u);
    }
    if(!final) {
        freescope_cache_clean_range(reinterpret_cast<const void*>(
            static_cast<std::uintptr_t>(FREESCOPE_C4_HARDWARE_SNAPSHOT_ADDRESS)),
            sizeof(FreescopeC4HardwareSnapshot));
    }
}

void finishHardwareRun()
{
    auto& results = *active_workload->results;
    if(run_error != 0U) results.status = run_error;
    if(results.status == 0U) results.status = 1U;
    results.tick_isr_count = tick_isr_count;
    results.context_switch_count = context_switch_count;
    results.freertos_heap_total_bytes = configTOTAL_HEAP_SIZE;
    results.freertos_heap_peak_used_bytes = configTOTAL_HEAP_SIZE - xPortGetMinimumEverFreeHeapSize();
    if(render_task_handle != nullptr) {
        const auto free_words = static_cast<std::uint32_t>(uxTaskGetStackHighWaterMark(render_task_handle));
        results.render_stack_used_bytes = (kRenderStackWords - free_words) * sizeof(StackType_t);
    }
#if defined(FREESCOPE_C4_LIVE_ADC)
    results.acquisition_stack_used_bytes = acquisition_stack_used_bytes;
#endif
    results.gic_distributor_control = 0;
    results.gic_cpu_interface_control = 0;
    results.private_timer_control = 0;
    results.global_timer_control = 0;

    writeRegister(kPrivateTimer + 8u, 0u);
    writeRegister(kGicDistributor, 0u);
    writeRegister(kGicCpuInterface, 0u);
    __asm__ volatile("dsb sy\n\tcpsid if\n\tisb" ::: "memory");
    freescope_timer_stop();
    results.gic_distributor_control = readRegister(kGicDistributor);
    results.gic_cpu_interface_control = readRegister(kGicCpuInterface);
    results.private_timer_control = readRegister(kPrivateTimer + 8u);
    results.global_timer_control = readRegister(0xF8F00208u);
    saveHardwareSnapshot(false);
    copyResultsToOcm();
    freescope_cache_clean_range(reinterpret_cast<const void*>(
        static_cast<std::uintptr_t>(FREESCOPE_C4_FRAMEBUFFER_ADDRESS)),
        FREESCOPE_C4_FRAMEBUFFER_BYTES);
    auto* pixels = reinterpret_cast<const std::uint16_t*>(
        static_cast<std::uintptr_t>(FREESCOPE_C4_FRAMEBUFFER_ADDRESS));
    std::uint32_t run_count = 0;
    for(std::uint32_t index = 0; index < kPixelCount;) {
        const std::uint16_t pixel = pixels[index];
        std::uint32_t run = 1;
        while(index + run < kPixelCount && run < 65535U && pixels[index + run] == pixel) {
            ++run;
        }
        framebuffer_rle[4U + run_count++] = run | (static_cast<std::uint32_t>(pixel) << 16U);
        index += run;
    }
    framebuffer_rle[0] = 0x3443524Cu;
    framebuffer_rle[1] = FREESCOPE_C4_FRAMEBUFFER_BYTES;
    framebuffer_rle[2] = run_count * sizeof(std::uint32_t);
    framebuffer_rle[3] = results.framebuffer_crc32;
    freescope_cache_clean_range(framebuffer_rle, 16U + framebuffer_rle[2]);
    freescope_cache_clean_range(reinterpret_cast<const void*>(
        static_cast<std::uintptr_t>(FREESCOPE_C4_RESULT_ADDRESS)), sizeof(FreescopeC4Results));
    __asm__ volatile("dsb sy\n\tbkpt #0" ::: "memory");

    freescope_cache_disable();
    saveHardwareSnapshot(true);
    __asm__ volatile("dsb sy\n\tbkpt #1" ::: "memory");
    for(;;) __asm__ volatile("wfe");
}

void renderTask(void*)
{
    freescope::c4::runWorkload(*active_workload);
    finishHardwareRun();
}

#if defined(FREESCOPE_C4_LIVE_ADC)
void acquisitionTask(void*)
{
    for(std::uint32_t frame = 0; frame < 2U * FREESCOPE_C4_PHASE_FRAMES; ++frame) {
        freescope::c4::CaptureSlot* slot = nullptr;
        if(xQueueReceive(free_slots_queue, &slot, portMAX_DELAY) != pdPASS || slot == nullptr) {
            run_error = 3U;
            break;
        }
        const std::uint64_t start = freescope_timer_cycles();
        if(!freescope::c4::processLiveCapture(*slot, 12000U, false)) {
            run_error = 4U;
            break;
        }
        const std::uint64_t elapsed = freescope_timer_cycles() - start;
        slot->adc_sim_us = static_cast<std::uint32_t>(
            (elapsed * 1000000ULL + FREESCOPE_GLOBAL_TIMER_HZ / 2U) /
            FREESCOPE_GLOBAL_TIMER_HZ);
        if(xQueueSend(ready_slots_queue, &slot, portMAX_DELAY) != pdPASS) {
            run_error = 5U;
            break;
        }
    }
    const auto free_words = static_cast<std::uint32_t>(uxTaskGetStackHighWaterMark(nullptr));
    acquisition_stack_used_bytes = (kAcquisitionStackWords - free_words) * sizeof(StackType_t);
    if(run_error != 0U) {
        freescope::c4::CaptureSlot* failed_capture = nullptr;
        (void)xQueueSend(ready_slots_queue, &failed_capture, 0);
    }
    vTaskDelete(nullptr);
}
#endif

} // namespace

extern "C" volatile std::uint32_t UndefinedExceptionAddr;
extern "C" volatile std::uint32_t DataAbortAddr;
extern "C" volatile std::uint32_t PrefetchAbortAddr;

volatile std::uint32_t UndefinedExceptionAddr;
volatile std::uint32_t DataAbortAddr;
volatile std::uint32_t PrefetchAbortAddr;

extern "C" void FIQInterrupt(void) { stopOnException(); }
extern "C" void UndefinedException(void) { stopOnException(); }
extern "C" void DataAbortInterrupt(void) { stopOnException(); }
extern "C" void PrefetchAbortInterrupt(void) { stopOnException(); }

extern "C" void freescope_c4_setup_tick_interrupt(void)
{
    writeRegister(kGicDistributor, 0u);
    writeRegister(kGicCpuInterface, 0u);
    writeRegister(kGicDistributor + 0x180u, 0xffffffffu);
    *reinterpret_cast<volatile std::uint8_t*>(kGicDistributor + 0x400u + 29u) = 0xf0u;
    writeRegister(kGicCpuInterface + 0x008u, 2u);
    writeRegister(kGicCpuInterface + 0x004u, 0xffu);
    writeRegister(kPrivateTimer + 8u, 0u);
    writeRegister(kPrivateTimer + 0x0cu, 1u);
    writeRegister(kPrivateTimer, FREESCOPE_GLOBAL_TIMER_HZ / configTICK_RATE_HZ - 1u);
    writeRegister(kGicDistributor + 0x100u, 1u << 29);
    writeRegister(kGicCpuInterface, 1u);
    writeRegister(kGicDistributor, 1u);
    writeRegister(kPrivateTimer + 8u, 0x7u);
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}

extern "C" void freescope_c4_clear_tick_interrupt(void)
{
    writeRegister(kPrivateTimer + 0x0cu, 1u);
}

extern "C" void vApplicationFPUSafeIRQHandler(std::uint32_t acknowledge)
{
    if((acknowledge & 0x3ffu) == 29u) {
        FreeRTOS_Tick_Handler();
        ++tick_isr_count;
    }
}

extern "C" void freescope_c4_trace_switched_out(void)
{
    context_switch_start = freescope_timer_cycles();
}

extern "C" void freescope_c4_trace_switched_in(void)
{
    if(context_switch_start != 0U) ++context_switch_count;
    context_switch_start = 0U;
}

extern "C" void vApplicationGetIdleTaskMemory(StaticTask_t** task_buffer,
                                                StackType_t** stack_buffer,
                                                std::uint32_t* stack_size)
{
    *task_buffer = &idle_task_tcb;
    *stack_buffer = idle_task_stack;
    *stack_size = configMINIMAL_STACK_SIZE;
}

extern "C" void vApplicationMallocFailedHook(void) { stopOnException(); }
extern "C" void vApplicationStackOverflowHook(TaskHandle_t, char*) { stopOnException(); }

#if defined(FREESCOPE_C4_LIVE_ADC)
extern "C" bool freescope_c4_take_live_capture(freescope::c4::CaptureSlot*& slot)
{
    if(run_error != 0U) return false;
    if(xQueueReceive(ready_slots_queue, &slot, portMAX_DELAY) != pdPASS) return false;
    return slot != nullptr;
}
extern "C" void freescope_c4_release_live_capture(freescope::c4::CaptureSlot* slot)
{
    if(slot != nullptr) (void)xQueueSend(free_slots_queue, &slot, portMAX_DELAY);
}
#endif

extern "C" int freescope_c4_start_freertos(freescope::c4::WorkloadContext* context)
{
    active_workload = context;
    render_task_handle = nullptr;
    acquisition_task_handle = nullptr;
    tick_isr_count = 0;
    context_switch_count = 0;
    run_error = 0;
#if defined(FREESCOPE_C4_LIVE_ADC)
    free_slots_queue = xQueueCreateStatic(kLiveQueueCapacity, sizeof(freescope::c4::CaptureSlot*),
        aligned_free_queue_bytes, &free_queue_storage);
    ready_slots_queue = xQueueCreateStatic(kLiveQueueCapacity, sizeof(freescope::c4::CaptureSlot*),
        ready_queue_bytes, &ready_queue_storage);
    if(free_slots_queue == nullptr || ready_slots_queue == nullptr) return 0;
    for(std::uint32_t index = 0; index < kLiveQueueCapacity; ++index) {
        freescope::c4::CaptureSlot* slot = &live_slots[index];
        if(xQueueSend(free_slots_queue, &slot, 0) != pdPASS) return 0;
    }
    if(xTaskCreate(acquisitionTask, "AcqDSP", kAcquisitionStackWords, nullptr,
                   tskIDLE_PRIORITY + 3U, &acquisition_task_handle) != pdPASS) return 0;
#endif
    if(xTaskCreate(renderTask, "ScopeUI", kRenderStackWords, nullptr,
                   tskIDLE_PRIORITY + 2U, &render_task_handle) != pdPASS) return 0;
    vPortInstallFreeRTOSVectorTable();
    vTaskStartScheduler();
    return 0;
}
