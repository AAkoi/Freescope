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

inline std::uint16_t clampY(int y)
{
    return static_cast<std::uint16_t>(y < 0 ? 0 : (y >= kHeight ? kHeight - 1 : y));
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
    /* Collect global overlay occlusion rects (Menu, Toast, Notification popover, Keyboard). */
    lv_area_t global_clips[4]{};
    int global_clip_count = 0;
    if(model.menuOpen()) {
        global_clips[global_clip_count++] = ui::pixelArea(
            ui::kDialogArea.x1, ui::kDialogArea.y1, ui::kNavArea.x2, ui::kNavArea.y2);
    }
    if(model.toastState().visible) {
        constexpr int tw = 560;
        constexpr int th = 48;
        const int tx = (ui::kScreenW - tw) / 2;
        const int ty = ui::kDiagramY + 14;
        global_clips[global_clip_count++] = ui::pixelArea(tx, ty, tx + tw - 1, ty + th - 1);
    }
    if(view.notificationsOpen()) {
        constexpr int nw = 420;
        constexpr int nh = 42 + 6 * 48;
        const int nx = ui::kStatusX + 330 + 170 + 330 + 100 - nw;
        const int ny = ui::kDiagramY;
        global_clips[global_clip_count++] = ui::pixelArea(nx, ny, nx + nw - 1, ny + nh - 1);
    }
    if(view.keyboardOpen()) {
        constexpr int kw = 1760;
        constexpr int kh = 216;
        const int kx = (ui::kScreenW - kw) / 2;
        const int ky = ui::kSignalBarY - kh;
        global_clips[global_clip_count++] = ui::pixelArea(kx, ky, kx + kw - 1, ui::kSignalBarY - 1);
    }

    for(int pane = 0; pane < geometry.count; ++pane) {
        const auto area = ui::pixelArea(geometry.areas[static_cast<std::size_t>(pane)].x1,
                                        geometry.areas[static_cast<std::size_t>(pane)].y1,
                                        geometry.areas[static_cast<std::size_t>(pane)].x2,
                                        geometry.areas[static_cast<std::size_t>(pane)].y2);
        const int width = lv_area_get_width(&area);
        const int height = lv_area_get_height(&area);
        const int center_y = area.y1 + height / 2;
        const std::uint32_t mask = geometry.masks[static_cast<std::size_t>(pane)];
        lv_area_t pane_clips[5]{};
        int pane_clip_count = 0;
        for(int ci = 0; ci < global_clip_count; ++ci) {
            const auto& r = global_clips[ci];
            if(r.x2 >= area.x1 && r.x1 <= area.x2 && r.y2 >= area.y1 && r.y1 <= area.y2) {
                pane_clips[pane_clip_count++] = r;
            }
        }
        const bool is_spec_pane =
            (mask & (1U << model.selectedChannelIndex())) != 0U ||
            (pane == 0 && (geometry.masks[0] & (1U << model.selectedChannelIndex())) == 0U &&
             (geometry.count < 2 || (geometry.masks[1] & (1U << model.selectedChannelIndex())) == 0U) &&
             (geometry.count < 3 || (geometry.masks[2] & (1U << model.selectedChannelIndex())) == 0U) &&
             (geometry.count < 4 || (geometry.masks[3] & (1U << model.selectedChannelIndex())) == 0U));
        if(is_spec_pane && model.spectrumEnabled()) {
            const int iw = (area.x2 - area.x1) * 44 / 100;
            const int ih = (area.y2 - area.y1) * 38 / 100;
            const int s_right = area.x2 - 12;
            const int s_top = area.y1 + 44;
            pane_clips[pane_clip_count++] = lv_area_t{s_right - iw, s_top, s_right, s_top + ih};
        }
        const int effective_pane_bottom =
            (pane == 0 && model.zoomState().active)
                ? std::min<int>(area.y2, area.y2 - (area.y2 - area.y1) * 30 / 100 - 1)
                : static_cast<int>(area.y2);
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
                const bool is_gnd = settings.coupling == Coupling::GND;
                const double ac_remove = settings.coupling == Coupling::AC ? source.measurements.meanVolts : 0.0;
                const double per_code_volts = is_gnd ? 0.0 : (source.voltsPerCode / 256.0);
                /* Precompute Y-pixel fixed-point Q16 affine coefficients (eliminates all 64-bit divides). */
                const double px_per_div = static_cast<double>(height) * 0.1;
                const double y_slope = -(per_code_volts / settings.voltsPerDivision) * sign * px_per_div;
                const double base_divisions =
                    (is_gnd ? 0.0 : ((source.offsetVolts - ac_remove + settings.offsetVolts) /
                                     settings.voltsPerDivision * sign)) +
                    settings.offsetDivisions;
                const std::int32_t y_scale_q16 = static_cast<std::int32_t>(std::llround(y_slope * 65536.0));
                const std::int32_t y_base_q16 = static_cast<std::int32_t>(
                    std::llround((static_cast<double>(center_y) - base_divisions * px_per_div) * 65536.0)) + 32768;

                const double first_position =
                    (capture->triggerTimeSeconds + first_time) * source.sampleRateHz -
                    static_cast<double>(source.firstSample);
                const double samples_per_column = time_span * source.sampleRateHz /
                                                  static_cast<double>(width);
                const std::int64_t step_q16 = static_cast<std::int64_t>(std::llround(samples_per_column * 65536.0));
                std::int64_t pos_q16 = static_cast<std::int64_t>(std::llround(first_position * 65536.0));
                const std::int64_t max_pos_q16 = static_cast<std::int64_t>(source.sampleCount) << 16;
                const std::size_t max_sample = source.sampleCount - 1;
                const std::int16_t* const min_samples = source.samples;
                const std::int16_t* const max_samples = source.maximumSamples;
                const std::uint16_t color = colors[channel];

                const int pane_left = area.x1;
                const int pane_right = area.x2;
                const int pane_top = area.y1;
                const int pane_bottom = effective_pane_bottom;
                pane_masks_[pane] |= 1U << channel;
                auto* spans = previous_[channel][pane];
                std::fill(spans + pane_left, spans + pane_right + 1, Span{});

                for(int column = 0; column < width; ++column, pos_q16 += step_q16) {
                    const std::int64_t end_q16 = pos_q16 + step_q16;
                    const std::int64_t mid_q16 = (pos_q16 + end_q16) >> 1;
                    if(mid_q16 < 0 || mid_q16 >= max_pos_q16) {
                        continue;
                    }
                    std::size_t begin = pos_q16 > 0 ? static_cast<std::size_t>(pos_q16 >> 16) : 0u;
                    std::size_t finish = end_q16 > 0 ? static_cast<std::size_t>(end_q16 >> 16) : 0u;
                    if(begin > max_sample) begin = max_sample;
                    if(finish > max_sample) finish = max_sample;
                    if(finish < begin) {
                        begin = static_cast<std::size_t>(mid_q16 >> 16);
                        if(begin > max_sample) begin = max_sample;
                        finish = begin;
                    }
                    std::int16_t min_code = min_samples[begin];
                    std::int16_t max_code = max_samples != nullptr ? max_samples[begin] : min_code;
                    if(max_samples == nullptr) {
                        for(std::size_t sample = begin + 1; sample <= finish; ++sample) {
                            const std::int16_t v = min_samples[sample];
                            if(v < min_code) min_code = v;
                            if(v > max_code) max_code = v;
                        }
                    } else {
                        for(std::size_t sample = begin + 1; sample <= finish; ++sample) {
                            const std::int16_t lo = min_samples[sample];
                            const std::int16_t hi = max_samples[sample];
                            if(lo < min_code) min_code = lo;
                            if(hi > max_code) max_code = hi;
                        }
                    }
                    const int y0 = clampY((y_base_q16 + static_cast<std::int32_t>(min_code) * y_scale_q16) >> 16);
                    const int y1 = clampY((y_base_q16 + static_cast<std::int32_t>(max_code) * y_scale_q16) >> 16);
                    int top = y0 < y1 ? y0 : y1;
                    int bottom = y0 < y1 ? y1 : y0;
                    top = top - 1 > pane_top ? top - 1 : pane_top;
                    bottom = bottom + 1 < pane_bottom ? bottom + 1 : pane_bottom;
                    const int x = pane_left + column;
                    int right = x + 1 <= pane_right ? x + 1 : pane_right;
                    bool has_col_clip = false;
                    if(pane_clip_count > 0) {
                        for(int ci = 0; ci < pane_clip_count; ++ci) {
                            const auto& r = pane_clips[ci];
                            if(x >= r.x1 && x <= r.x2 && bottom >= r.y1 && top <= r.y2) {
                                if(top >= r.y1 && bottom <= r.y2) { top = bottom + 1; break; }
                                if(bottom >= r.y1 && bottom <= r.y2 && top < r.y1) { bottom = r.y1 - 1; }
                                else if(top >= r.y1 && top <= r.y2 && bottom > r.y2) { top = r.y2 + 1; }
                                else { has_col_clip = true; }
                            }
                            if(right != x && right >= r.x1 && right <= r.x2 && bottom >= r.y1 && top <= r.y2) {
                                right = x;
                            }
                        }
                    }
                    if(top > bottom) continue;
                    auto& span = spans[x];
                    span.first = static_cast<std::int16_t>(span.first < 0 ? top :
                        std::min<int>(span.first, top));
                    span.last = static_cast<std::int16_t>(std::max<int>(span.last, bottom));
                    if(right != x) {
                        spans[right] = {static_cast<std::int16_t>(top),
                                        static_cast<std::int16_t>(bottom)};
                    }
                    auto offset = static_cast<std::size_t>(top) * kWidth + static_cast<std::size_t>(x);
                    const int dx = right - x;
                    if(!has_col_clip) {
                        for(int y = top; y <= bottom; ++y, offset += kWidth) {
                            framebuffer[offset] = color;
                            framebuffer[offset + static_cast<std::size_t>(dx)] = color;
                            markDirty(x, right, y);
                        }
                        stats.drawnPixels += (bottom - top + 1) * (dx + 1);
                    } else {
                        for(int y = top; y <= bottom; ++y, offset += kWidth) {
                            bool blocked = false;
                            for(int ci = 0; ci < pane_clip_count; ++ci) {
                                const auto& r = pane_clips[ci];
                                if(x >= r.x1 && x <= r.x2 && y >= r.y1 && y <= r.y2) { blocked = true; break; }
                            }
                            if(blocked) continue;
                            framebuffer[offset] = color;
                            framebuffer[offset + static_cast<std::size_t>(dx)] = color;
                            markDirty(x, right, y);
                            stats.drawnPixels += (dx + 1);
                        }
                    }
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
