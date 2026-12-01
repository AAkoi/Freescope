#include "rgb565_waveform.hpp"

#include "ui_theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

extern "C" {
#include "cache.h"
#include "timer.h"
}

namespace freescope::c4 {
namespace {

constexpr int kWidth = 2160;
constexpr int kHeight = 1080;
constexpr std::size_t kFrameBytes = static_cast<std::size_t>(kWidth) * kHeight * sizeof(std::uint16_t);

std::uint16_t rgb565(unsigned rgb, int intensity)
{
    const unsigned red = ((rgb >> 16) & 0xffU) * static_cast<unsigned>(intensity) / 100U;
    const unsigned green = ((rgb >> 8) & 0xffU) * static_cast<unsigned>(intensity) / 100U;
    const unsigned blue = (rgb & 0xffU) * static_cast<unsigned>(intensity) / 100U;
    return static_cast<std::uint16_t>(((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3));
}

std::uint16_t q88ToY(std::int16_t sample, std::int64_t base_q16, std::int64_t scale_q16,
                     int height, int center_y)
{
    const std::int64_t divisions_q16 = base_q16 + static_cast<std::int64_t>(sample) * scale_q16;
    const std::int64_t offset = (divisions_q16 * height + (divisions_q16 >= 0 ? 327680 : -327680)) /
                                655360;
    return static_cast<std::uint16_t>(std::clamp<std::int64_t>(center_y - offset, 0, kHeight - 1));
}

} // namespace

void Rgb565WaveformRenderer::reset()
{
    pane_count_ = 0;
    background_revision_ = 0;
    waveform_revision_ = 0;
    background_valid_ = false;
}

void Rgb565WaveformRenderer::cacheBackground(const std::uint16_t* framebuffer,
                                              std::uint16_t* background,
                                              std::uint64_t revision)
{
    std::memcpy(background, framebuffer, kFrameBytes);
    background_revision_ = revision;
    background_valid_ = true;
}

void Rgb565WaveformRenderer::markDirty(int left, int right, int y)
{
    if(left < dirty_min_x_[y]) dirty_min_x_[y] = static_cast<std::int16_t>(left);
    if(right > dirty_max_x_[y]) dirty_max_x_[y] = static_cast<std::int16_t>(right);
}

void Rgb565WaveformRenderer::restorePrevious(std::uint16_t* framebuffer,
                                             const std::uint16_t* background,
                                             WaveformRenderStats& stats)
{
    for(std::size_t channel = 0; channel < 4; ++channel) {
        for(int pane = 0; pane < pane_count_; ++pane) {
            if((pane_masks_[pane] & (1U << channel)) == 0U) continue;
            for(int x = pane_left_[pane]; x <= pane_right_[pane]; ++x) {
                const Span span = previous_[channel][pane][x];
                if(span.first < 0) {
                    continue;
                }
                for(int y = span.first; y <= span.last; ++y) {
                    const auto index = static_cast<std::size_t>(y) * kWidth +
                                       static_cast<std::size_t>(x);
                    framebuffer[index] = background[index];
                    markDirty(x, x, y);
                    ++stats.restoredPixels;
                }
            }
        }
    }
}

void Rgb565WaveformRenderer::drawCurrent(const ScopeModel& model, const ScopeView& view,
                                          std::uint16_t* framebuffer,
                                          WaveformRenderStats& stats)
{
    const ExternalCaptureView* capture = model.externalCapture();
    pane_count_ = 0;
    if(capture == nullptr) {
        return;
    }
    const DiagramGeometry geometry = view.diagramGeometry();
    pane_count_ = geometry.count;
    for(int pane = 0; pane < pane_count_; ++pane) {
        const auto area = ui::pixelArea(geometry.areas[static_cast<std::size_t>(pane)].x1,
                                        geometry.areas[static_cast<std::size_t>(pane)].y1,
                                        geometry.areas[static_cast<std::size_t>(pane)].x2,
                                        geometry.areas[static_cast<std::size_t>(pane)].y2);
        pane_left_[pane] = static_cast<std::int16_t>(area.x1);
        pane_right_[pane] = static_cast<std::int16_t>(area.x2);
        pane_masks_[pane] = 0U;
    }
    const double first_time = model.screenTime(0.0);
    const double time_span = model.screenTime(1.0) - first_time;
    if(time_span <= 0.0) {
        return;
    }

    const int intensity = std::clamp(model.displaySettings().intensity, 0, 100);
    std::uint16_t colors[4]{};
    for(std::size_t channel = 0; channel < 4; ++channel) {
        colors[channel] = rgb565(ui::channelColorValue(channel), intensity);
    }
    const bool clip_menu = model.menuOpen();
    const lv_area_t menu_area = ui::pixelArea(
        ui::kDialogArea.x1, ui::kDialogArea.y1, ui::kNavArea.x2, ui::kNavArea.y2);

    for(int pane = 0; pane < geometry.count; ++pane) {
        const auto area = ui::pixelArea(geometry.areas[static_cast<std::size_t>(pane)].x1,
                                        geometry.areas[static_cast<std::size_t>(pane)].y1,
                                        geometry.areas[static_cast<std::size_t>(pane)].x2,
                                        geometry.areas[static_cast<std::size_t>(pane)].y2);
        const int width = lv_area_get_width(&area);
        const int height = lv_area_get_height(&area);
        const int center_y = area.y1 + height / 2;
        const std::uint32_t mask = geometry.masks[static_cast<std::size_t>(pane)];
        for(int pass = 0; pass < 2; ++pass) {
            for(std::size_t channel = 0; channel < capture->channelCount; ++channel) {
                if((mask & (1U << channel)) == 0U || !model.channels()[channel].enabled ||
                   static_cast<int>(channel == model.selectedChannelIndex()) != pass) {
                    continue;
                }
                const auto& source = capture->channels[channel];
                if(source.samples == nullptr || source.sampleCount == 0) {
                    continue;
                }
                const auto& settings = model.channels()[channel];
                const double sign = settings.invert ? -1.0 : 1.0;
                const double per_code_volts = source.voltsPerCode / 256.0;
                const std::int64_t scale_q16 = static_cast<std::int64_t>(std::llround(
                    per_code_volts / settings.voltsPerDivision * sign * 65536.0));
                const double base_divisions = (source.offsetVolts + settings.offsetVolts) /
                                              settings.voltsPerDivision * sign +
                                              settings.offsetDivisions;
                const std::int64_t base_q16 = static_cast<std::int64_t>(std::llround(
                    base_divisions * 65536.0));
                const double first_position =
                    (capture->triggerTimeSeconds + first_time) * source.sampleRateHz -
                    static_cast<double>(source.firstSample);
                const double samples_per_column = time_span * source.sampleRateHz /
                                                  static_cast<double>(width);
                const int pane_left = area.x1;
                const int pane_right = area.x2;
                pane_masks_[pane] |= 1U << channel;
                auto* spans = previous_[channel][pane];
                std::fill(spans + pane_left, spans + pane_right + 1, Span{});
                for(int column = 0; column < width; ++column) {
                    const double start = first_position + column * samples_per_column;
                    const double end = first_position + (column + 1) * samples_per_column;
                    const double midpoint = (start + end) * 0.5;
                    if(midpoint < 0.0 || midpoint >= static_cast<double>(source.sampleCount)) {
                        continue;
                    }
                    std::size_t begin = static_cast<std::size_t>(std::max(0.0, std::floor(start)));
                    std::size_t finish = static_cast<std::size_t>(std::min(
                        static_cast<double>(source.sampleCount - 1), std::floor(end)));
                    if(begin >= source.sampleCount) {
                        begin = source.sampleCount - 1;
                    }
                    if(finish < begin) {
                        begin = static_cast<std::size_t>(midpoint);
                        finish = begin;
                    }
                    std::int16_t min_code = source.samples[begin];
                    std::int16_t max_code = source.maximumSamples != nullptr ?
                        source.maximumSamples[begin] : source.samples[begin];
                    for(std::size_t sample = begin + 1; sample <= finish; ++sample) {
                        min_code = std::min(min_code, source.samples[sample]);
                        const std::int16_t value = source.maximumSamples != nullptr ?
                            source.maximumSamples[sample] : source.samples[sample];
                        max_code = std::max(max_code, value);
                    }
                    const auto y0 = q88ToY(min_code, base_q16, scale_q16, height, center_y);
                    const auto y1 = q88ToY(max_code, base_q16, scale_q16, height, center_y);
                    int top = std::min<int>(y0, y1);
                    int bottom = std::max<int>(y0, y1);
                    top = std::max(static_cast<int>(area.y1), top - 1);
                    bottom = std::min(static_cast<int>(area.y2), bottom + 1);
                    const int x = pane_left + column;
                    if(clip_menu && x >= menu_area.x1 && x <= menu_area.x2) {
                        bottom = std::min(bottom, static_cast<int>(menu_area.y1) - 1);
                    }
                    if(top > bottom) continue;
                    int right = std::min(x + 1, pane_right);
                    if(clip_menu && right >= menu_area.x1 && right <= menu_area.x2 &&
                       bottom >= menu_area.y1) {
                        right = x;
                    }
                    auto& span = spans[x];
                    span.first = static_cast<std::int16_t>(span.first < 0 ? top :
                        std::min<int>(span.first, top));
                    span.last = static_cast<std::int16_t>(std::max<int>(span.last, bottom));
                    if(right != x) {
                        spans[right] = {static_cast<std::int16_t>(top),
                                        static_cast<std::int16_t>(bottom)};
                    }
                    auto offset = static_cast<std::size_t>(top) * kWidth + x;
                    for(int y = top; y <= bottom; ++y, offset += kWidth) {
                        framebuffer[offset] = colors[channel];
                        framebuffer[offset + (right - x)] = colors[channel];
                        markDirty(x, right, y);
                    }
                    stats.drawnPixels += (bottom - top + 1) * (right - x + 1);
                }
            }
        }
    }
}

WaveformRenderStats Rgb565WaveformRenderer::render(const ScopeModel& model, const ScopeView& view,
                                                   std::uint16_t* framebuffer,
                                                   std::uint16_t* background,
                                                   bool fullDiagramRedraw)
{
    WaveformRenderStats stats;
    std::fill(std::begin(dirty_min_x_), std::end(dirty_min_x_), static_cast<std::int16_t>(kWidth));
    std::fill(std::begin(dirty_max_x_), std::end(dirty_max_x_), static_cast<std::int16_t>(-1));
    if(!background_valid_ || fullDiagramRedraw || model.revision() != background_revision_) {
        cacheBackground(framebuffer, background, model.revision());
        stats.copiedBackground = true;
    }
    else {
        restorePrevious(framebuffer, background, stats);
    }
    drawCurrent(model, view, framebuffer, stats);
    waveform_revision_ = model.waveformRevision();

    FreescopeCacheRange ranges[kHeight];
    std::size_t range_count = 0;
    for(int y = 0; y < kHeight; ++y) {
        if(dirty_max_x_[y] < 0) {
            continue;
        }
        const auto offset = static_cast<std::size_t>(y) * kWidth +
                            static_cast<std::size_t>(dirty_min_x_[y]);
        const auto pixel_count = static_cast<std::size_t>(dirty_max_x_[y] - dirty_min_x_[y] + 1);
        ranges[range_count++] = {framebuffer + offset, pixel_count * sizeof(std::uint16_t)};
        const auto address = reinterpret_cast<std::uintptr_t>(framebuffer + offset) & ~std::uintptr_t{31};
        const auto end = (reinterpret_cast<std::uintptr_t>(framebuffer + offset) +
                          pixel_count * sizeof(std::uint16_t) + 31U) & ~std::uintptr_t{31};
        stats.cacheLines += static_cast<std::uint32_t>((end - address) / 32U);
    }
    stats.cleanRanges = static_cast<std::uint32_t>(range_count);
    if(range_count != 0) {
        const std::uint64_t clean_start = freescope_timer_cycles();
        freescope_cache_clean_ranges(ranges, range_count);
        const std::uint64_t clean_end = freescope_timer_cycles();
        stats.cache_clean_us = static_cast<std::uint32_t>(
            (1000000ULL * (clean_end - clean_start) + freescope_timer_hz() / 2U) /
            freescope_timer_hz());
    }
    return stats;
}

} // namespace freescope::c4
