#include "c4_benchmark.hpp"

#include "c4_port.hpp"
#include "ui_theme.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <numeric>

extern "C" {
#include "cache.h"
}

#if defined(FREESCOPE_C4_LIVE_ADC) && !defined(FREESCOPE_HOST)
extern "C" bool freescope_c4_take_live_capture(freescope::c4::CaptureSlot*& slot);
extern "C" void freescope_c4_release_live_capture(freescope::c4::CaptureSlot* slot);
#endif

namespace freescope::c4 {
namespace {

constexpr std::uint32_t kVariant = FREESCOPE_C4_VARIANT_ID;
constexpr bool kDirect = FREESCOPE_C4_DIRECT != 0;
constexpr bool kFastPath = FREESCOPE_C4_FASTPATH != 0;

enum class Phase : std::uint32_t { LiveWaveform, MenuInteract, IdleClock };
constexpr const char* kPhaseNames[3] = {"live_waveform", "menu_interact", "idle_clock"};

struct FrameSample {
    std::uint32_t adc_us = 0;
    std::uint32_t model_us = 0;
    std::uint32_t update_us = 0;
    std::uint32_t render_us = 0;
    std::uint32_t copy_us = 0;
    std::uint32_t clean_us = 0;
    std::uint32_t total_us = 0;
    std::uint32_t drawn_pixels = 0;
    std::uint32_t restored_pixels = 0;
    std::uint32_t cache_lines = 0;
    std::uint32_t clean_ranges = 0;
    std::uint32_t allocations = 0;
};

std::uint32_t cyclesToUs(std::uint64_t cycles)
{
    const std::uint32_t frequency = timerFrequencyHz();
    return static_cast<std::uint32_t>((cycles * 1000000ULL + frequency / 2U) / frequency);
}

std::uint32_t crc32(const void* data, std::size_t size)
{
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::uint32_t crc = 0xffffffffU;
    for(std::size_t index = 0; index < size; ++index) {
        crc ^= bytes[index];
        for(int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1) ^ (0xedb88320U & mask);
        }
    }
    return ~crc;
}

std::uint32_t percentile95(const std::uint32_t* values)
{
    std::uint32_t sorted[FREESCOPE_C4_PHASE_FRAMES];
    std::copy_n(values, FREESCOPE_C4_PHASE_FRAMES, sorted);
    std::sort(std::begin(sorted), std::end(sorted));
    return sorted[(FREESCOPE_C4_PHASE_FRAMES * 95U + 99U) / 100U - 1U];
}

const CaptureSlot* selectCapture(WorkloadContext& context, std::uint32_t frame,
                                 FrameSample& sample)
{
#if defined(FREESCOPE_C4_LIVE_ADC)
#if defined(FREESCOPE_HOST)
    (void)frame;
    static CaptureSlot live_slot;
    const std::uint64_t start = timerCycles();
    if(!processLiveCapture(live_slot, 12000U,
                           !context.model->measurementResults().empty())) {
        return nullptr;
    }
    sample.adc_us = cyclesToUs(timerCycles() - start);
    return &live_slot;
#else
    (void)context;
    (void)frame;
    CaptureSlot* slot = nullptr;
    if(!freescope_c4_take_live_capture(slot)) {
        return nullptr;
    }
    sample.adc_us = slot->adc_sim_us;
    return slot;
#endif
#else
    (void)context;
    (void)sample;
    return &captureSlot(frame);
#endif
}

void finishCapture(const CaptureSlot* slot)
{
#if defined(FREESCOPE_C4_LIVE_ADC) && !defined(FREESCOPE_HOST)
    freescope_c4_release_live_capture(const_cast<CaptureSlot*>(slot));
#else
    (void)slot;
#endif
}

FrameSample renderFrame(WorkloadContext& context, Phase phase, std::uint32_t frame,
                        std::uint32_t global_frame)
{
    FrameSample sample;
    const std::uint64_t total_start = timerCycles();
    const CaptureSlot* capture = nullptr;
    if(phase != Phase::IdleClock) {
        capture = selectCapture(context, global_frame, sample);
        if(capture == nullptr) {
            context.results->status = 2U;
            return sample;
        }
        const std::uint64_t model_start = timerCycles();
        if(!context.model->ingestExternalCapture(capture->view)) {
            finishCapture(capture);
            context.results->status = 2U;
            return sample;
        }
        sample.model_us = cyclesToUs(timerCycles() - model_start);
    }

    std::uint32_t tick_step = 16U;
    if(phase == Phase::MenuInteract) {
        if(frame == 0U) {
            context.view->setMenuVisible(true);
            context.model->dispatch(UiAction::TileActivate, 2);
        }
        else if(frame == 3U || frame == 6U || frame == 9U) {
            context.view->knobTurn(1);
        }
        else if(frame == 11U) {
            context.view->setMenuVisible(false);
        }
    }
    else if(phase == Phase::IdleClock) {
        if(frame == FREESCOPE_C4_PHASE_FRAMES - 1U) {
            tick_step = 1000U;
            context.model->advanceFixedClockSeconds(1U);
        }
    }
    advanceTicks(tick_step);
    const std::uint64_t update_start = timerCycles();
    context.view->refresh();
#if defined(FREESCOPE_C4_FULL_DIAGRAM_REDRAW)
    if(phase != Phase::IdleClock) context.view->invalidateDiagram();
#endif
    const std::uint64_t update_end = timerCycles();
    sample.update_us = cyclesToUs(update_end - update_start);

    const FlushStats before = flushStats();
    const std::uint64_t render_start = timerCycles();
    runLvglTimers();
    const std::uint64_t lvgl_end = timerCycles();
    const FlushStats after = flushStats();
    const std::uint64_t flush_copy_cycles = after.flush_copy_cycles - before.flush_copy_cycles;
    const std::uint64_t flush_clean_cycles = after.flush_clean_cycles - before.flush_clean_cycles;
    sample.copy_us = cyclesToUs(flush_copy_cycles);
    sample.clean_us = cyclesToUs(flush_clean_cycles);

    if(kDirect) {
        const bool full_background = phase != Phase::IdleClock &&
            (!kFastPath || context.model->revision() != context.last_model_revision);
        const bool waveformChanged = context.model->waveformRevision() !=
                                     context.waveform_renderer->waveformRevision();
        if(waveformChanged || full_background) {
            const std::uint64_t direct_start = timerCycles();
            const auto direct = context.waveform_renderer->render(*context.model, *context.view,
                context.framebuffer, context.background, full_background);
            const std::uint64_t direct_end = timerCycles();
            sample.render_us = cyclesToUs((lvgl_end - render_start) + (direct_end - direct_start));
            sample.clean_us += direct.cache_clean_us;
            sample.drawn_pixels = direct.drawnPixels;
            sample.restored_pixels = direct.restoredPixels;
            sample.cache_lines = direct.cacheLines +
                static_cast<std::uint32_t>(after.cache_lines - before.cache_lines);
            sample.clean_ranges = direct.cleanRanges;
            const auto phase_index = static_cast<std::uint32_t>(phase);
            ++context.results->waveform_frames[phase_index];
            context.results->background_copies[phase_index] += direct.copiedBackground;
            context.last_model_revision = context.model->revision();
        }
        else {
            sample.render_us = cyclesToUs(lvgl_end - render_start);
            sample.cache_lines = static_cast<std::uint32_t>(after.cache_lines - before.cache_lines);
        }
    }
    else {
        const std::uint64_t flush_cycles = flush_copy_cycles + flush_clean_cycles;
        sample.render_us = cyclesToUs((lvgl_end - render_start) > flush_cycles ?
                                      (lvgl_end - render_start) - flush_cycles : 0U);
        sample.cache_lines = static_cast<std::uint32_t>(after.cache_lines - before.cache_lines);
        sample.clean_ranges = static_cast<std::uint32_t>(after.flush_calls - before.flush_calls);
    }
    sample.total_us = cyclesToUs(timerCycles() - total_start);
    const std::uint32_t allocations = allocationCount();
    sample.allocations = allocations - context.last_allocation_count;
    context.last_allocation_count = allocations;
    finishCapture(capture);
    return sample;
}

FreescopeC4PhaseResult summarizePhase(WorkloadContext& context, Phase phase,
                                       const FrameSample* samples, std::uint32_t phase_crc)
{
    FreescopeC4PhaseResult result{};
    result.frames = FREESCOPE_C4_PHASE_FRAMES;
    result.crc32 = phase_crc;
    const std::uint32_t phase_index = static_cast<std::uint32_t>(phase);
    const std::uint32_t expected = context.expected_crc[phase_index];
    result.crc_pass = expected == 0U || expected == phase_crc;
    std::uint64_t adc_sum = 0;
    std::uint64_t model_sum = 0;
    std::uint64_t update_sum = 0;
    std::uint64_t render_sum = 0;
    std::uint64_t clean_sum = 0;
    std::uint64_t total_sum = 0;
    std::uint32_t totals[FREESCOPE_C4_PHASE_FRAMES];
    std::uint32_t update_values[FREESCOPE_C4_PHASE_FRAMES];
    std::uint32_t render_values[FREESCOPE_C4_PHASE_FRAMES];
    std::uint32_t copy_values[FREESCOPE_C4_PHASE_FRAMES];
    std::uint32_t clean_values[FREESCOPE_C4_PHASE_FRAMES];
    std::uint32_t adc_values[FREESCOPE_C4_PHASE_FRAMES];
    std::uint32_t within60 = 0;
    std::uint32_t within30 = 0;
    for(std::uint32_t frame = 0; frame < FREESCOPE_C4_PHASE_FRAMES; ++frame) {
        const auto& sample = samples[frame];
        adc_sum += sample.adc_us;
        model_sum += sample.model_us;
        update_sum += sample.update_us;
        render_sum += sample.render_us;
        clean_sum += sample.clean_us;
        total_sum += sample.total_us;
        totals[frame] = sample.total_us;
        update_values[frame] = sample.model_us + sample.update_us;
        render_values[frame] = sample.render_us;
        copy_values[frame] = sample.copy_us;
        clean_values[frame] = sample.clean_us;
        adc_values[frame] = sample.adc_us;
        result.max_total_us = std::max(result.max_total_us, sample.total_us);
        result.steady_heap_allocations += sample.allocations;
        result.drawn_pixels += sample.drawn_pixels;
        result.restored_pixels += sample.restored_pixels;
        result.cache_lines += sample.cache_lines;
        result.cache_clean_ranges += sample.clean_ranges;
        if(sample.total_us <= 16667U) ++within60;
        if(sample.total_us <= 33333U) ++within30;
    }
    result.mean_adc_sim_us = static_cast<std::uint32_t>(adc_sum / result.frames);
    result.mean_model_update_us = static_cast<std::uint32_t>(model_sum / result.frames);
    result.mean_ui_update_us = static_cast<std::uint32_t>(update_sum / result.frames);
    result.mean_render_us = static_cast<std::uint32_t>(render_sum / result.frames);
    result.mean_flush_clean_us = static_cast<std::uint32_t>(clean_sum / result.frames);
    result.mean_total_us = static_cast<std::uint32_t>(total_sum / result.frames);
    result.p95_total_us = percentile95(totals);
    result.headless_ddr_fps_milli = result.mean_total_us == 0 ? 0U :
        1000000000U / result.mean_total_us;
    result.within_60fps_pct = within60 * 100U / result.frames;
    result.within_30fps_pct = within30 * 100U / result.frames;
    const auto summarize = [](const std::uint32_t* values, std::uint32_t& mean,
                             std::uint32_t& minimum, std::uint32_t& maximum,
                             std::uint32_t& p95) {
        std::uint32_t sorted[FREESCOPE_C4_PHASE_FRAMES];
        std::copy_n(values, FREESCOPE_C4_PHASE_FRAMES, sorted);
        std::sort(std::begin(sorted), std::end(sorted));
        const std::uint64_t sum = std::accumulate(values,
            values + FREESCOPE_C4_PHASE_FRAMES, std::uint64_t{0});
        mean = static_cast<std::uint32_t>(sum / FREESCOPE_C4_PHASE_FRAMES);
        minimum = sorted[0];
        maximum = sorted[FREESCOPE_C4_PHASE_FRAMES - 1];
        p95 = sorted[(FREESCOPE_C4_PHASE_FRAMES * 95U + 99U) / 100U - 1U];
    };
    summarize(update_values, result.update_mean_us, result.update_min_us,
              result.update_max_us, result.update_p95_us);
    summarize(render_values, result.render_mean_us, result.render_min_us,
              result.render_max_us, result.render_p95_us);
    summarize(copy_values, result.copy_mean_us, result.copy_min_us,
              result.copy_max_us, result.copy_p95_us);
    summarize(clean_values, result.clean_mean_us, result.clean_min_us,
              result.clean_max_us, result.clean_p95_us);
    summarize(adc_values, result.adc_sim_mean_us, result.adc_sim_min_us,
              result.adc_sim_max_us, result.adc_sim_p95_us);
    summarize(totals, result.total_mean_us, result.total_min_us,
              result.total_max_us, result.total_p95_us);
    return result;
}

} // namespace

std::uint32_t framebufferCrc32(const std::uint16_t* framebuffer)
{
    freescope_cache_invalidate_range(framebuffer, FREESCOPE_C4_FRAMEBUFFER_BYTES);
    return crc32(framebuffer, FREESCOPE_C4_FRAMEBUFFER_BYTES);
}

void runWorkload(WorkloadContext& context)
{
    constexpr std::uint32_t phases = FREESCOPE_C4_PHASE_COUNT;
    FrameSample samples[FREESCOPE_C4_PHASE_FRAMES];
    std::uint32_t global_frame = 0;
    beginAllocationTracking();
    context.last_allocation_count = 0;
    for(std::uint32_t phase = 0; phase < phases; ++phase) {
        resetFlushStats();
        for(std::uint32_t frame = 0; frame < FREESCOPE_C4_PHASE_FRAMES; ++frame, ++global_frame) {
            samples[frame] = renderFrame(context, static_cast<Phase>(phase), frame, global_frame);
        }
        endAllocationTracking();
        const FlushStats phase_flush = flushStats();
        context.results->flush_calls[phase] = static_cast<std::uint32_t>(phase_flush.flush_calls);
        context.results->flush_pixels[phase] = static_cast<std::uint32_t>(phase_flush.dirty_pixels);
        const auto phase_crc = framebufferCrc32(context.framebuffer);
        context.results->phases[phase] = summarizePhase(context, static_cast<Phase>(phase),
                                                         samples, phase_crc);
        beginAllocationTracking();
        context.last_allocation_count = 0;
    }
    endAllocationTracking();
    context.results->steady_heap_allocations = 0;
    for(const auto& phase : context.results->phases) {
        context.results->steady_heap_allocations += phase.steady_heap_allocations;
    }
    context.results->framebuffer_crc32 = framebufferCrc32(context.framebuffer);
}

void writeExpectedCrcHeader(const char* path, const std::uint32_t crc[3],
                            const std::uint16_t* framebuffer)
{
    std::FILE* output = std::fopen(path, "wb");
    if(output == nullptr) {
        return;
    }
    std::fprintf(output, "#ifndef FREESCOPE_C4_EXPECTED_CRC_H\n#define FREESCOPE_C4_EXPECTED_CRC_H\n\n");
    for(std::size_t phase = 0; phase < 3; ++phase) {
        std::fprintf(output, "#define C4_EXPECTED_CRC_%u 0x%08Xu\n",
                     static_cast<unsigned>(phase), static_cast<unsigned>(crc[phase]));
    }
    std::size_t sample = 0;
    constexpr std::size_t pixels = static_cast<std::size_t>(FREESCOPE_C4_WIDTH) *
                                   FREESCOPE_C4_HEIGHT;
    while(sample < pixels && framebuffer[sample] == 0U) ++sample;
    if(sample < pixels) {
        std::fprintf(output, "#define C4_SAMPLE_X %uU\n#define C4_SAMPLE_Y %uU\n"
                     "#define C4_SAMPLE_RGB565 0x%04Xu\n",
                     static_cast<unsigned>(sample % FREESCOPE_C4_WIDTH),
                     static_cast<unsigned>(sample / FREESCOPE_C4_WIDTH),
                     static_cast<unsigned>(framebuffer[sample]));
    }
    std::fprintf(output, "\n#endif\n");
    std::fclose(output);
}

} // namespace freescope::c4
