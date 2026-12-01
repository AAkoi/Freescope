#include "c4_benchmark.hpp"
#include "c4_port.hpp"

#if !defined(FREESCOPE_HOST)
#include "expected_crc_c4.h"
#endif

#include "scope_view.hpp"
#include "ui_theme.hpp"

#include "acquisition.hpp"

#if !defined(FREESCOPE_HOST)
extern "C" {
#include "FreeRTOS.h"
#include "task.h"
#include "cache.h"
#include "timer.h"
}
#endif

#include <cstdint>
#include <cstdio>
#include <cstring>

static_assert(sizeof(freescope::ScopeModel) < 65536,
              "ScopeModel must stay smaller than 64 KiB on the C4 target");

namespace {

using namespace freescope;
using namespace freescope::c4;

#if defined(FREESCOPE_HOST)
std::uint16_t framebuffer[FREESCOPE_C4_WIDTH * FREESCOPE_C4_HEIGHT];
std::uint16_t background[FREESCOPE_C4_WIDTH * FREESCOPE_C4_HEIGHT];
#else
std::uint16_t* const framebuffer = reinterpret_cast<std::uint16_t*>(
    static_cast<std::uintptr_t>(FREESCOPE_C4_FRAMEBUFFER_ADDRESS));
__attribute__((section(".c4_background"), aligned(64)))
std::uint16_t background[FREESCOPE_C4_WIDTH * FREESCOPE_C4_HEIGHT];
#endif

ScopeModel model;
ScopeView* view;
Rgb565WaveformRenderer waveform_renderer;
FreescopeC4Results results{};
WorkloadContext workload{};

dsp::AdcMode selectedAdcMode()
{
#if defined(FREESCOPE_C4_SINGLE_ADC)
    return dsp::AdcMode::Single;
#else
    return dsp::AdcMode::Quad;
#endif
}

bool initializeApplication()
{
    ui::scale.factor = 1.0;
#if !defined(FREESCOPE_HOST)
    *reinterpret_cast<volatile std::uint32_t*>(static_cast<std::uintptr_t>(0x00020030u)) = 0xc4000006u;
    freescope_timer_init();
    freescope_cache_enable();
#endif
    std::memset(framebuffer, 0, FREESCOPE_C4_FRAMEBUFFER_BYTES);
    std::memset(background, 0, FREESCOPE_C4_FRAMEBUFFER_BYTES);
#if !defined(FREESCOPE_HOST)
    freescope_cache_clean_range(framebuffer, FREESCOPE_C4_FRAMEBUFFER_BYTES);
    freescope_cache_clean_range(background, FREESCOPE_C4_FRAMEBUFFER_BYTES);
#endif
    if(!initializeCapturePipeline(selectedAdcMode())) {
        return false;
    }
    if(!prepareCaptureSlots()) {
        return false;
    }
#if !defined(FREESCOPE_HOST)
    *reinterpret_cast<volatile std::uint32_t*>(static_cast<std::uintptr_t>(0x00020030u)) = 0xc4000007u;
#endif

    const bool partial = FREESCOPE_C4_DIRECT == 0;
    initializeDisplay(framebuffer, partial);
    ui::initFonts();
    lv_group_t* group = lv_group_create();
    if(group == nullptr) {
        return false;
    }
    lv_group_set_default(group);

#if defined(FREESCOPE_C4_SINGLE_ADC)
    model.dispatch(UiAction::ToggleChannel, 1);
    model.dispatch(UiAction::ToggleChannel, 2);
    model.dispatch(UiAction::SelectChannel, 0);
    if(!model.setChannelVoltsPerDivision(0, 0.2) ||
       !model.setTimebaseSecondsPerDivision(200.0e-9)) {
        return false;
    }
#else
    model.dispatch(UiAction::ToggleChannel, 3);
    model.setChannelOffsetDivisions(3, 0.0);
    for(std::size_t channel = 0; channel < 4; ++channel) {
        if(!model.setChannelVoltsPerDivision(channel, 0.2)) {
            return false;
        }
    }
    if(!model.setTimebaseSecondsPerDivision(1.0e-6)) {
        return false;
    }
#endif
    model.setFixedClock(2026, 12, 1, 12, 0, 0);
    if(!model.ingestExternalCapture(captureSlot(0).view)) {
        return false;
    }

    view = new ScopeView(model, group);
    if(FREESCOPE_C4_DIRECT != 0) {
        view->setDirectWaveformMode(true);
    }
    view->build();
#if !defined(FREESCOPE_HOST)
    *reinterpret_cast<volatile std::uint32_t*>(static_cast<std::uintptr_t>(0x00020030u)) = 0xc4000008u;
#endif
    view->refresh();
    advanceTicks(20);
    runLvglTimers();
    advanceTicks(20);
    runLvglTimers();
    waveform_renderer.reset();
    if(FREESCOPE_C4_DIRECT != 0) {
        (void)waveform_renderer.render(model, *view, framebuffer, background, true);
    }

    results = {};
    results.magic = FREESCOPE_C4_RESULT_MAGIC;
    results.version = FREESCOPE_C4_RESULT_VERSION;
    results.experiment_id = FREESCOPE_C4_VARIANT_ID;
    results.width = FREESCOPE_C4_WIDTH;
    results.height = FREESCOPE_C4_HEIGHT;
    results.timer_hz = timerFrequencyHz();
    results.total_frames = FREESCOPE_C4_FRAME_COUNT;
    results.phase_count = FREESCOPE_C4_PHASE_COUNT;
    results.adc_mode = static_cast<std::uint32_t>(selectedAdcMode());
    results.regime = FREESCOPE_C4_VARIANT_ID == 4 ? 1U : 0U;
    results.aggregate_sample_rate_mhz = 1000U;
    results.model_size_bytes = sizeof(ScopeModel);
    results.background_address = static_cast<std::uint32_t>(
        reinterpret_cast<std::uintptr_t>(background));

    workload.model = &model;
    workload.view = view;
    workload.framebuffer = framebuffer;
    workload.background = background;
    workload.waveform_renderer = &waveform_renderer;
    workload.results = &results;
    workload.last_model_revision = model.revision();
#if defined(FREESCOPE_HOST)
    workload.expected_crc[0] = 0;
    workload.expected_crc[1] = 0;
    workload.expected_crc[2] = 0;
#else
    workload.expected_crc[0] = C4_EXPECTED_CRC_0;
    workload.expected_crc[1] = C4_EXPECTED_CRC_1;
    workload.expected_crc[2] = C4_EXPECTED_CRC_2;
#endif
    return true;
}

#if defined(FREESCOPE_HOST)
bool writeFile(const char* path, const void* data, std::size_t size)
{
    std::FILE* output = std::fopen(path, "wb");
    if(output == nullptr) return false;
    const bool written = std::fwrite(data, 1, size, output) == size;
    std::fclose(output);
    return written;
}

int hostMain(int argc, char** argv)
{
    const char* header_path = nullptr;
    const char* framebuffer_path = nullptr;
    for(int index = 1; index < argc; ++index) {
        if(std::strcmp(argv[index], "--emit-header") == 0 && index + 1 < argc) {
            header_path = argv[++index];
        }
        else if(std::strcmp(argv[index], "--framebuffer") == 0 && index + 1 < argc) {
            framebuffer_path = argv[++index];
        }
    }
    if(!initializeApplication()) {
        std::fprintf(stderr, "C4 host reference initialization failed\n");
        return 2;
    }
    runWorkload(workload);
    if(results.status != 0U) {
        std::fprintf(stderr, "C4 host capture failed\n");
        return 6;
    }
    std::uint32_t phase_crc[3]{};
    for(std::size_t phase = 0; phase < 3; ++phase) {
        phase_crc[phase] = results.phases[phase].crc32;
        std::printf("C4_REF experiment=%u phase=%s crc32=0x%08x frames=%u alloc=%u\n",
                    results.experiment_id, phase == 0 ? "live_waveform" :
                    (phase == 1 ? "menu_interact" : "idle_clock"),
                    results.phases[phase].crc32, results.phases[phase].frames,
                    results.phases[phase].steady_heap_allocations);
    }
    if(header_path != nullptr) {
        writeExpectedCrcHeader(header_path, phase_crc, framebuffer);
    }
    std::size_t sample = 0;
    constexpr std::size_t pixel_count = static_cast<std::size_t>(FREESCOPE_C4_WIDTH) *
                                        FREESCOPE_C4_HEIGHT;
    while(sample < pixel_count && framebuffer[sample] == 0U) ++sample;
    if(sample == pixel_count) {
        std::fprintf(stderr, "C4 final framebuffer is entirely black\n");
        return 5;
    }
    std::printf("C4_SAMPLE x=%u y=%u rgb565=0x%04x\n",
                static_cast<unsigned>(sample % FREESCOPE_C4_WIDTH),
                static_cast<unsigned>(sample / FREESCOPE_C4_WIDTH), framebuffer[sample]);
    if(framebuffer_path != nullptr && !writeFile(framebuffer_path, framebuffer,
                                                   FREESCOPE_C4_FRAMEBUFFER_BYTES)) {
        std::fprintf(stderr, "Unable to write host reference framebuffer\n");
        return 3;
    }
    if(results.steady_heap_allocations != 0U) {
        std::fprintf(stderr, "C4 steady-state heap allocations were %u\n",
                     results.steady_heap_allocations);
        return 4;
    }
    return 0;
}
#else
extern "C" void vPortInstallFreeRTOSVectorTable(void);
extern "C" int freescope_c4_start_freertos(WorkloadContext* context);

int targetMain()
{
    if(!initializeApplication()) {
        results.status = 2U;
        auto* output = reinterpret_cast<volatile std::uint32_t*>(
            static_cast<std::uintptr_t>(FREESCOPE_C4_RESULT_ADDRESS));
        *output = results.magic;
        for(;;) __asm__ volatile("wfe");
    }
    return freescope_c4_start_freertos(&workload);
}
#endif

} // namespace

extern "C" int main(int argc, char** argv)
{
#if defined(FREESCOPE_HOST)
    return hostMain(argc, argv);
#else
    (void)argc;
    (void)argv;
    return targetMain();
#endif
}
