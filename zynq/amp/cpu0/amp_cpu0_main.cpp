#include "amp_cpu0_internal.hpp"

#include "amp_ipc.h"
#include "capture_pipeline.hpp"
#include "c4_port.hpp"
#include "deep_memory.hpp"
#include "rgb565_waveform.hpp"
#include "stm32_link_bridge.hpp"

extern "C" {
#include "FreeRTOS.h"
#include "task.h"
#include "cache.h"
#include "timer.h"
}

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

extern "C" void amp_cpu0_teardown_park(void);

namespace freescope::amp::cpu0 {

using namespace freescope::c4;

ScopeModel model;
freescope::amp::Stm32LinkBridge stm32_link;
ScopeView* view;

namespace {

constexpr std::uint32_t kHeight = 1080u;
constexpr std::size_t kPixels = static_cast<std::size_t>(kWidth) * kHeight;
constexpr std::uintptr_t kRleAddress = 0x11000000u;
constexpr std::size_t kRleCapacityBytes = 0x00800000u;
constexpr std::uintptr_t kTelemetryAddress = 0x00020000u;
constexpr std::uint32_t kTimerControl = 0xF8F00608u;
constexpr std::uint32_t kGicDControl = 0xF8F01000u;
constexpr std::uint32_t kGicCControl = 0xF8F00100u;

auto* const ipc = reinterpret_cast<volatile FreescopeAmpIpc*>(0x0F000000u);
auto* const ocm_status = reinterpret_cast<volatile FreescopeAmpStatus*>(kTelemetryAddress);
auto* const framebuffer = reinterpret_cast<std::uint16_t*>(kFramebufferAddress);
auto* const background = reinterpret_cast<std::uint16_t*>(kBackgroundAddress);
Rgb565WaveformRenderer renderer;
std::uint32_t frame_durations[128];
std::uint32_t frame_duration_count;
std::uint32_t last_model_revision;
std::uint32_t last_waveform_revision;
StaticTask_t idle_tcb;

StackType_t idle_stack[configMINIMAL_STACK_SIZE];

inline std::uint32_t readRegister(std::uintptr_t address)
{
    return *reinterpret_cast<volatile std::uint32_t*>(address);
}

inline void writeRegister(std::uintptr_t address, std::uint32_t value)
{
    *reinterpret_cast<volatile std::uint32_t*>(address) = value;
}

inline std::uint32_t readSctlr()
{
    std::uint32_t value;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(value));
    return value;
}

inline std::uint32_t readActlr()
{
    std::uint32_t value;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(value));
    return value;
}

void publishOcmTelemetry(std::uint32_t state)
{
    ocm_status->magic = FREESCOPE_AMP_MAGIC;
    ocm_status->version = FREESCOPE_AMP_VERSION;
    ocm_status->state = state;
    ocm_status->cpu0_ready = ipc->cpu0_ready;
    ocm_status->cpu1_ready = ipc->cpu1_ready;
    ocm_status->teardown_req = ipc->teardown_req;
    ocm_status->cpu1_parked = ipc->cpu1_parked;
    ocm_status->cpu0_parked = ipc->cpu0_parked;
    ocm_status->ui_frames_rendered = ipc->ui_frames_rendered;
    ocm_status->ui_last_frame_us = ipc->ui_last_frame_us;
    ocm_status->ui_mean_frame_us = ipc->ui_mean_frame_us;
    ocm_status->ui_p95_frame_us = ipc->ui_p95_frame_us;
    ocm_status->ui_fps_milli = ipc->ui_fps_milli;
    ocm_status->model_revision = ipc->model_revision;
    ocm_status->waveform_revision = ipc->waveform_revision;
    ocm_status->steady_heap_allocs = ipc->steady_heap_allocs;
    ocm_status->adc_mode = ipc->adc_mode;
    ocm_status->rle_encoded_bytes = ipc->rle_encoded_bytes;
    ocm_status->framebuffer_crc32 = ipc->framebuffer_crc32;
    __asm__ volatile("dsb sy" ::: "memory");
}

std::uint64_t last_ui_revision = ~std::uint64_t{0};

} // namespace

void invalidateUiRevision()
{
    last_ui_revision = ~std::uint64_t{0};
}

void refreshFrame()
{
    const std::uint64_t rev = model.revision();
    const bool ui_changed = (rev != last_ui_revision);
    view->refresh();
    if (ui_changed) {
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(nullptr);
        last_ui_revision = rev;
    } else {
        runLvglTimers();
    }
    (void)renderer.render(model, *view, framebuffer, background, ui_changed);
}

namespace {

void encodeFramebuffer()
{
    auto* output = reinterpret_cast<volatile std::uint32_t*>(kRleAddress);
    const std::size_t maxWords = kRleCapacityBytes / sizeof(std::uint32_t);
    static std::uint32_t crcTable[256];
    static bool crcInit = false;
    if (!crcInit) {
        for (std::uint32_t i = 0u; i < 256u; ++i) {
            std::uint32_t c = i;
            for (unsigned b = 0u; b < 8u; ++b)
                c = (c & 1u) ? (0xedb88320u ^ (c >> 1u)) : (c >> 1u);
            crcTable[i] = c;
        }
        crcInit = true;
    }
    const auto* rawBytes = reinterpret_cast<const std::uint8_t*>(framebuffer);
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0u; i < kPixels * sizeof(std::uint16_t); ++i)
        crc = crcTable[(crc ^ rawBytes[i]) & 0xffu] ^ (crc >> 8u);
    crc ^= 0xffffffffu;

    std::size_t count = 0u;
    for (std::size_t pixel = 0u; pixel < kPixels;) {
        const std::uint16_t color = framebuffer[pixel];
        std::uint32_t run = 1u;
        while (pixel + run < kPixels && run < 65535u && framebuffer[pixel + run] == color) ++run;
        if (count + 4u >= maxWords) { count = 0u; break; }
        output[4u + count++] = run | (static_cast<std::uint32_t>(color) << 16u);
        pixel += run;
    }
    output[0] = 0x3443524Cu;
    output[1] = static_cast<std::uint32_t>(kPixels * sizeof(std::uint16_t));
    output[2] = static_cast<std::uint32_t>(count * sizeof(std::uint32_t));
    output[3] = crc;
    ipc->framebuffer_crc32 = crc;
    ipc->rle_encoded_bytes = count == 0u ? 0u : static_cast<std::uint32_t>(16u + count * sizeof(std::uint32_t));
    if (count != 0u) freescope_cache_clean_range(reinterpret_cast<const void*>(kRleAddress),
                                                  16u + count * sizeof(std::uint32_t));
}

void scopeUiTask(void*)
{
    stm32_link.init(nullptr); /* Safe volatile stub until STM32 physical SPI/I2C pins are finalized */
    stm32_link.setSingleShotHook(
        [](bool armed, void*) {
            single_shot_armed = armed;
            if (armed) {
                single_armed_rev = deepMemoryPool().revision();
                deep_config_dirty = true;
            }
        },
        nullptr);
    model.setPreAutoSetHook([](void*) { prepareInstrumentAutoSet(); }, nullptr);
    model.setExternalHistoryHook(
        [](std::uint64_t frameIdx, void*) -> bool { return selectInstrumentHistoryFrame(frameIdx); },
        nullptr);
    (void)stm32_link.syncFrontend(model);
    ipc->cpu0_ready = FREESCOPE_AMP_CPU0_READY;
    ocm_status->active_sctlr = readSctlr();
    ocm_status->active_actlr = readActlr();
    ocm_status->active_scu_ctrl = readRegister(0xF8F00000u);
    ocm_status->active_l2_ctrl = readRegister(0xF8F02100u);
    publishOcmTelemetry(1u);
    __asm__ volatile("dsb sy" ::: "memory");
    std::uint32_t clock_frames = 0u;
    std::uint64_t last_publish_cycles = 0u;
    std::uint64_t last_ui_cycles = 0u;
    std::uint64_t last_bus_tick_cycles = 0u;
    std::uint64_t last_bus_tick_revision = model.revision();
    std::uint64_t last_published_rev = ~std::uint64_t{0};
    const std::uint64_t publish_interval_cycles = freescope_timer_hz() / 100u; /* 100 Hz max IPC wave push (>60 Hz WS) */
    const std::uint64_t ui_refresh_cycles = freescope_timer_hz() / 3u;         /* 3 Hz live measurement/clock UI sync */
    const std::uint64_t bus_refresh_cycles = freescope_timer_hz() / 10u;      /* 10 Hz live bus decode and UI sync */
    for (;;) {
        beginAllocationTracking();
        FreescopeAmpCommand command{};
        while (freescope_amp_command_pop(ipc, &command)) {
            char response[128] = "ERR invalid command\n";
            if (applyCommand(command.cmd, response, sizeof(response))) {
                if (std::strncmp(response, "ERR invalid command", 19u) == 0) {
                    std::snprintf(response, sizeof(response), "OK\n");
                }
            }
            /* Never block SCPI or mutate a stopped capture: flag deep re-arm if config changed. */
            const double maxTb = maxActiveTimebase(model);
            if (model.targetRecordLength() != deep_last_depth ||
                std::fabs(maxTb - deep_last_tb) > maxTb * 1e-6) {
                deep_config_dirty = true;
            }
            /* Publish updated ScopeModel state + full UI view-model before acknowledging (< 1 ms!). */
            const std::uint64_t now_cmd = freescope_timer_cycles();
            publishWave(static_cast<std::uint32_t>(now_cmd * 1000000u / freescope_timer_hz()));
            publishUi();
            last_publish_cycles = now_cmd;
            last_ui_cycles = now_cmd;
            last_published_rev = model.revision();
            freescope_amp_set_response(ipc, command.seq, response);
        }
        (void)stm32_link.pollEvents(model);
        (void)stm32_link.syncFrontend(model);
        const std::uint64_t start = freescope_timer_cycles();
        const bool newlyCommitted = stepAcquisition(start);
        updateRollOffset(static_cast<std::uint32_t>(start * 1000000u / freescope_timer_hz()));
        if (model.busSearchActive() ||
            (model.busConfig().enabled && (model.revision() != last_bus_tick_revision ||
                                          start - last_bus_tick_cycles >= bus_refresh_cycles))) {
            model.tickBus();
            last_bus_tick_cycles = start;
            last_bus_tick_revision = model.revision();
        }
        if (newlyCommitted && !model.busConfig().enabled) {
            publishUi();
            last_ui_cycles = start;
        }
        advanceTicks(1u);
        refreshFrame();
        const std::uint64_t mid = freescope_timer_cycles();
        const bool revChanged = model.revision() != last_published_rev;
        if (revChanged || (mid - last_publish_cycles) >= publish_interval_cycles) {
            publishWave(static_cast<std::uint32_t>(mid * 1000000u / freescope_timer_hz()));
            last_publish_cycles = mid;
        }
        const bool busEnabled = model.busConfig().enabled;
        const auto ui_interval = busEnabled ? bus_refresh_cycles : ui_refresh_cycles;
        if (revChanged || ((mid - last_ui_cycles) >= ui_interval &&
                           (busEnabled || model.resultTableVisible() || model.xyMode() ||
                            (model.menuOpen() && model.page() == MenuPage::Measurement)))) {
            publishUi();
            last_ui_cycles = mid;
            last_published_rev = model.revision();
        }
        endAllocationTracking();
        const std::uint64_t end = freescope_timer_cycles();
        const std::uint32_t elapsed = static_cast<std::uint32_t>((end - start) * 1000000u / freescope_timer_hz());
        model.tickToast(static_cast<double>(elapsed) * 1.0e-6);
        frame_durations[frame_duration_count++ % 128u] = elapsed;
        ipc->ui_last_frame_us = elapsed;
        ++ipc->ui_frames_rendered;
        ipc->ui_mean_frame_us = ipc->ui_frames_rendered == 1u ? elapsed : (ipc->ui_mean_frame_us * 7u + elapsed) / 8u;
        ipc->ui_fps_milli = ipc->ui_mean_frame_us == 0u ? 1000000u : 1000000000u / ipc->ui_mean_frame_us;
        ipc->steady_heap_allocs += allocationCount();
        ipc->adc_mode = 4u;
        last_model_revision = static_cast<std::uint32_t>(model.revision());
        last_waveform_revision = static_cast<std::uint32_t>(model.waveformRevision());
        if (++clock_frames >= 100u) {
            model.advanceFixedClockSeconds(1u);
            clock_frames = 0u;
        }
        if ((ipc->ui_frames_rendered & 15u) == 0u) {
            const std::size_t count = std::min<std::size_t>(frame_duration_count, 128u);
            std::uint32_t ordered[128];
            for (std::size_t i = 0u; i < count; ++i) ordered[i] = frame_durations[i];
            std::sort(ordered, ordered + count);
            if (count != 0u) ipc->ui_p95_frame_us = ordered[((count - 1u) * 95u) / 100u];
        }
        if (ipc->ui_frames_rendered % 10u == 0u) publishOcmTelemetry(1u);
        if (ipc->teardown_req != 0u) break;
    }

    const std::uint64_t deadline = freescope_timer_cycles() +
        (static_cast<std::uint64_t>(freescope_timer_hz()) * 3u);
    while (ipc->cpu1_parked == 0u && freescope_timer_cycles() < deadline) { }
    refreshFrame();
    encodeFramebuffer();
    ocm_status->teardown_req = ipc->teardown_req;
    ocm_status->cpu1_parked = ipc->cpu1_parked;
    writeRegister(kTimerControl, 0u);
    writeRegister(kGicCControl, 0u);
    __asm__ volatile("dsb sy\n\tcpsid if\n\tisb" ::: "memory");
    if (ipc->cpu1_parked == 0u) {
        /* Refuse to disable shared GICD/PL310/SCU while CPU1 has not confirmed parked. */
        ocm_status->error_code = 1u;
        ocm_status->teardown_gicd_ctlr = readRegister(kGicDControl);
        ocm_status->teardown_gicc_ctlr = readRegister(kGicCControl);
        ocm_status->teardown_timer_ctlr = readRegister(kTimerControl);
        ocm_status->teardown_sctlr = readSctlr();
        ocm_status->teardown_actlr = readActlr();
        ocm_status->teardown_scu_ctrl = readRegister(0xF8F00000u);
        ocm_status->teardown_l2_ctrl = readRegister(0xF8F02100u);
        publishOcmTelemetry(4u);
        __asm__ volatile("dsb sy" ::: "memory");
        amp_cpu0_teardown_park();
    }
    writeRegister(kGicDControl, 0u);
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
    ocm_status->teardown_gicd_ctlr = readRegister(kGicDControl);
    ocm_status->teardown_gicc_ctlr = readRegister(kGicCControl);
    ocm_status->teardown_timer_ctlr = readRegister(kTimerControl);
    freescope_cache_disable();
    ipc->cpu0_parked = 1u;
    ocm_status->cpu0_parked = 1u;
    ocm_status->teardown_sctlr = readSctlr();
    ocm_status->teardown_actlr = readActlr();
    ocm_status->teardown_scu_ctrl = readRegister(0xF8F00000u);
    ocm_status->teardown_l2_ctrl = readRegister(0xF8F02100u);
    publishOcmTelemetry(3u);
    __asm__ volatile("dsb sy" ::: "memory");
    amp_cpu0_teardown_park();
}

} // namespace

} // namespace freescope::amp::cpu0

using namespace freescope;
using namespace freescope::c4;
using namespace freescope::amp::cpu0;

extern "C" void FreeRTOS_Tick_Handler(void);
extern "C" void vPortInstallFreeRTOSVectorTable(void);
extern "C" volatile std::uint32_t UndefinedExceptionAddr;
extern "C" volatile std::uint32_t DataAbortAddr;
extern "C" volatile std::uint32_t PrefetchAbortAddr;
volatile std::uint32_t UndefinedExceptionAddr;
volatile std::uint32_t DataAbortAddr;
volatile std::uint32_t PrefetchAbortAddr;
extern "C" void FIQInterrupt(void) { for (;;) __asm__ volatile("wfi"); }
extern "C" void UndefinedException(void) { for (;;) __asm__ volatile("wfi"); }
extern "C" void DataAbortInterrupt(void) { for (;;) __asm__ volatile("wfi"); }
extern "C" void PrefetchAbortInterrupt(void) { for (;;) __asm__ volatile("wfi"); }
extern "C" void freescope_c4_trace_switched_out(void) { }
extern "C" void freescope_c4_trace_switched_in(void) { }
extern "C" __attribute__((noinline, used)) void amp_cpu0_teardown_park(void)
{
    __asm__ volatile("cps #0x13\n\tisb" ::: "memory");
    for (;;) __asm__ volatile("wfi");
}
extern "C" void freescope_c4_clear_tick_interrupt(void) { writeRegister(0xF8F0060Cu, 1u); }
extern "C" void freescope_c4_setup_tick_interrupt(void)
{
    writeRegister(kGicCControl, 0u);
    writeRegister(kGicDControl, 0u);
    writeRegister(0xF8F01180u, 0xffffffffu);
    *reinterpret_cast<volatile std::uint8_t*>(0xF8F0141Du) = 0xF0u;
    writeRegister(kGicCControl + 8u, 2u);
    writeRegister(kGicCControl + 4u, 0xffu);
    writeRegister(0xF8F00608u, 0u);
    writeRegister(0xF8F0060Cu, 1u);
    writeRegister(0xF8F00600u, FREESCOPE_GLOBAL_TIMER_HZ / configTICK_RATE_HZ - 1u);
    writeRegister(0xF8F01100u, 1u << 29u);
    writeRegister(kGicCControl, 1u);
    writeRegister(kGicDControl, 1u);
    writeRegister(0xF8F00608u, 7u);
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}
extern "C" void vApplicationFPUSafeIRQHandler(std::uint32_t iar)
{
    if ((iar & 0x3ffu) == 29u) FreeRTOS_Tick_Handler();
}
extern "C" void vApplicationGetIdleTaskMemory(StaticTask_t** tcb, StackType_t** stack, std::uint32_t* words)
{
    *tcb = &idle_tcb; *stack = idle_stack; *words = configMINIMAL_STACK_SIZE;
}
extern "C" void vApplicationMallocFailedHook(void) { for (;;) __asm__ volatile("wfi"); }
extern "C" void vApplicationStackOverflowHook(TaskHandle_t, char*) { for (;;) __asm__ volatile("wfi"); }

extern "C" int main(void)
{
    std::memset(reinterpret_cast<void*>(kTelemetryAddress), 0, sizeof(FreescopeAmpStatus));
    ocm_status->magic = FREESCOPE_AMP_MAGIC;
    ocm_status->version = FREESCOPE_AMP_VERSION;
    freescope_cache_enable();
    freescope_timer_init();
    (void)deepMemoryPool().attach(
        reinterpret_cast<DeepMemoryStorage*>(kDeepMemoryBankA),
        reinterpret_cast<DeepMemoryStorage*>(kDeepMemoryBankB));
    std::memset(framebuffer, 0, kPixels * sizeof(std::uint16_t));
    std::memset(background, 0, kPixels * sizeof(std::uint16_t));
    if (!initializeCapturePipeline(dsp::AdcMode::Quad) || !prepareCaptureSlots())
        for (;;) __asm__ volatile("wfi");

    ui::scale.factor = 1.0;
    initializeDisplay(framebuffer, false);
    ui::initFonts();
    lv_group_t* group = lv_group_create();
    if (group == nullptr) for (;;) __asm__ volatile("wfi");
    lv_group_set_default(group);
    lv_indev_t* touch_indev = lv_indev_create();
    if (touch_indev != nullptr) {
        lv_indev_set_type(touch_indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(touch_indev, [](lv_indev_t*, lv_indev_data_t* data) {
            freescope::amp::Stm32TouchSnapshot t{};
            if (!stm32_link.popTouch(t)) {
                t = stm32_link.touch();
            }
            data->point.x = static_cast<std::int32_t>(t.x);
            data->point.y = static_cast<std::int32_t>(t.y);
            data->state = t.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
            data->continue_reading = stm32_link.touchPendingCount() > 0u;
        });
    }
    model.dispatch(UiAction::ToggleChannel, 3);
    model.dispatch(UiAction::SelectChannel, 0);
    for (std::size_t ch = 0u; ch < 4u; ++ch) (void)model.setChannelVoltsPerDivision(ch, 0.2);
    (void)model.setTimebaseSecondsPerDivision(1.0e-6);
    model.setFixedClock(2026, 12, 1, 12, 0, 0);
    (void)model.ingestExternalCapture(captureSlot(0u).view);
    view = new ScopeView(model, group, []() -> std::uint32_t {
        // CPU0 advances the LVGL clock once per frame.
        return static_cast<std::uint32_t>(freescope_timer_cycles() / (FREESCOPE_GLOBAL_TIMER_HZ / 1000u));
    });
    view->setDirectWaveformMode(true);
    view->build();
    renderer.reset();
    refreshFrame();
    std::memset(reinterpret_cast<void*>(0x0F000000u), 0, sizeof(FreescopeAmpIpc));
    ipc->magic = FREESCOPE_AMP_MAGIC;
    ipc->version = FREESCOPE_AMP_VERSION;
    publishWave(0u);
    publishUi();
    if (xTaskCreate(scopeUiTask, "ScopeUI", 32768u, nullptr, tskIDLE_PRIORITY + 2u, nullptr) != pdPASS)
        for (;;) __asm__ volatile("wfi");
    vPortInstallFreeRTOSVectorTable();
    vTaskStartScheduler();
    return 1;
}
