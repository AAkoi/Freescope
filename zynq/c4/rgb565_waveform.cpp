#include "rgb565_waveform.hpp"

#include "deep_memory.hpp"
#include "display_dsp.hpp"
#include "ui_theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

extern "C" {
#include "cache.h"
#include "timer.h"
}

namespace freescope::c4 {
namespace {

constexpr int kWidth = 2160;
constexpr int kHeight = 1080;
constexpr int kMaxGlobalClips = 12;
constexpr std::size_t kFrameBytes = static_cast<std::size_t>(kWidth) * kHeight * sizeof(std::uint16_t);
constexpr std::uint8_t kPhosphorHitBoost = 22U;
constexpr std::uint8_t kPhosphorDecayStep = 5U;

/* 2.22 MiB static digital phosphor intensity map: (channel << 6) | heat(1..63), 0 = empty. */
alignas(64) std::uint8_t g_phosphor_map[kHeight][kWidth];
/* Static persistent per-column Envelope min/max Y bounds (survives STOP/menu/toast). */
std::int16_t g_env_min_y[4][4][kWidth];
std::int16_t g_env_max_y[4][4][kWidth];
std::uint8_t g_env_valid[4][4][kWidth];

inline std::uint16_t packRgb565(unsigned r, unsigned g, unsigned b)
{
    if(r > 255U) r = 255U;
    if(g > 255U) g = 255U;
    if(b > 255U) b = 255U;
    return static_cast<std::uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

std::uint16_t rgb565(unsigned rgb, int intensity)
{
    const unsigned red = ((rgb >> 16) & 0xffU) * static_cast<unsigned>(intensity) / 100U;
    const unsigned green = ((rgb >> 8) & 0xffU) * static_cast<unsigned>(intensity) / 100U;
    const unsigned blue = (rgb & 0xffU) * static_cast<unsigned>(intensity) / 100U;
    return packRgb565(red, green, blue);
}

inline std::uint16_t clampY(int y)
{
    return static_cast<std::uint16_t>(y < 0 ? 0 : (y >= kHeight ? kHeight - 1 : y));
}

std::uint64_t computeAxisHash(const ScopeModel& model, const DiagramGeometry& g)
{
    std::uint64_t h = 1469598103934665603ULL;
    auto mix = [&](std::uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(static_cast<std::uint64_t>(g.count));
    mix(static_cast<std::uint64_t>(g.splitX));
    mix(static_cast<std::uint64_t>(g.splitY));
    mix(static_cast<std::uint64_t>(g.bounds.y2));
    for(int i = 0; i < g.count; ++i) mix(g.masks[static_cast<std::size_t>(i)]);
    mix(static_cast<std::uint64_t>(std::llround(model.secondsPerDivision() * 1e12)));
    mix(static_cast<std::uint64_t>(std::llround(model.horizontalPositionDivisions() * 1e4)));
    mix(static_cast<std::uint64_t>(std::llround(model.triggerDelaySeconds() * 1e12)));
    mix(static_cast<std::uint64_t>(model.acquisitionMode()));
    mix(model.zoomState().active ? 1ULL : 0ULL);
    for(std::size_t ch = 0; ch < 4; ++ch) {
        const auto& c = model.channels()[ch];
        mix(c.enabled ? 1ULL : 0ULL);
        mix(static_cast<std::uint64_t>(model.channelTimebaseIndex(ch)));
        mix(static_cast<std::uint64_t>(std::llround(c.voltsPerDivision * 1e6)));
        mix(static_cast<std::uint64_t>(std::llround(c.offsetVolts * 1e6)));
        mix(static_cast<std::uint64_t>(std::llround(c.offsetDivisions * 1e4)));
        mix(static_cast<std::uint64_t>(c.coupling));
        mix(c.invert ? 1ULL : 0ULL);
        mix(static_cast<std::uint64_t>(c.probeRatioIndex));
    }
    return h;
}

int collectGlobalClips(const ScopeModel& model, const ScopeView& view,
                       const DiagramGeometry& geometry, lv_area_t (&out)[kMaxGlobalClips])
{
    int count = 0;
    const auto push = [&](lv_area_t area) {
        if(count < kMaxGlobalClips) out[count++] = area;
    };
    if(model.menuOpen()) {
        push(ui::pixelArea(ui::kDialogArea.x1, ui::kDialogArea.y1, ui::kNavArea.x2, ui::kNavArea.y2));
    }
    if(model.busConfig().enabled) {
        const auto table = view.busTableArea();
        push(ui::pixelArea(table.x1, table.y1, table.x2, table.y2));
        const auto ribbon = view.busRibbonArea(geometry);
        if(ribbon.x1 <= ribbon.x2) push(ui::pixelArea(ribbon.x1, ribbon.y1, ribbon.x2, ribbon.y2));
    }
    if(model.toastState().visible) {
        constexpr int tw = 560;
        constexpr int th = 48;
        const int tx = (ui::kScreenW - tw) / 2;
        const int bottomLimit = model.busConfig().enabled ? view.busTableArea().y1 :
            (model.resultTableVisible() ? ui::kSignalBarY - ui::kResultTableH : ui::kSignalBarY);
        const int ty = bottomLimit - th - 14;
        push(ui::pixelArea(tx, ty, tx + tw - 1, ty + th - 1));
    }
    if(view.notificationsOpen()) {
        constexpr int nw = 420;
        constexpr int nh = 42 + 6 * 48;
        const int nx = ui::kStatusX + 330 + 170 + 330 + 100 - nw;
        const int ny = ui::kDiagramY;
        push(ui::pixelArea(nx, ny, nx + nw - 1, ny + nh - 1));
    }
    if(view.keyboardOpen()) {
        constexpr int kw = 1760;
        constexpr int kh = 216;
        const int kx = (ui::kScreenW - kw) / 2;
        const int ky = ui::kSignalBarY - kh;
        push(ui::pixelArea(kx, ky, kx + kw - 1, ui::kSignalBarY - 1));
    }
    if(model.spectrumEnabled() && geometry.count > 0) {
        int specPane = 0;
        for(int p = 0; p < geometry.count; ++p) {
            if((geometry.masks[static_cast<std::size_t>(p)] & (1U << model.selectedChannelIndex())) != 0U) {
                specPane = p;
                break;
            }
        }
        const auto area = ui::pixelArea(geometry.areas[static_cast<std::size_t>(specPane)].x1,
                                        geometry.areas[static_cast<std::size_t>(specPane)].y1,
                                        geometry.areas[static_cast<std::size_t>(specPane)].x2,
                                        geometry.areas[static_cast<std::size_t>(specPane)].y2);
        const int iw = (area.x2 - area.x1) * 48 / 100;
        const int ih = (area.y2 - area.y1) * 38 / 100;
        const int s_right = area.x2 - 12;
        const int s_top = area.y1 + 14;
        push({s_right - iw, s_top, s_right, s_top + ih});
    }
    int zoomPane = 0;
    for(int p = 0; p < geometry.count; ++p) {
        if((geometry.masks[static_cast<std::size_t>(p)] & (1U << model.selectedChannelIndex())) != 0U) {
            zoomPane = p;
            break;
        }
    }
    if(model.zoomState().active && geometry.count > 0) {
        const auto area = ui::pixelArea(geometry.areas[static_cast<std::size_t>(zoomPane)].x1,
                                        geometry.areas[static_cast<std::size_t>(zoomPane)].y1,
                                        geometry.areas[static_cast<std::size_t>(zoomPane)].x2,
                                        geometry.areas[static_cast<std::size_t>(zoomPane)].y2);
        const int zTop = area.y2 - (area.y2 - area.y1) * 30 / 100;
        push({area.x1, zTop, area.x2, area.y2});
    }
    if(model.xyMode() && geometry.count > 0) {
        int xyPane = 0;
        for(int p = 0; p < geometry.count; ++p) {
            if((geometry.masks[static_cast<std::size_t>(p)] & (1U << model.selectedChannelIndex())) != 0U) {
                xyPane = p;
                break;
            }
        }
        const auto area = ui::pixelArea(geometry.areas[static_cast<std::size_t>(xyPane)].x1,
                                        geometry.areas[static_cast<std::size_t>(xyPane)].y1,
                                        geometry.areas[static_cast<std::size_t>(xyPane)].x2,
                                        geometry.areas[static_cast<std::size_t>(xyPane)].y2);
        const int xl = area.x1 + 92;
        const int yt = area.y1 + 14;
        const int yLim = (xyPane == zoomPane && model.zoomState().active)
            ? (area.y2 - (area.y2 - area.y1) * 30 / 100 - 8) : (area.y2 - 22);
        const int xLim = model.spectrumEnabled()
            ? (area.x2 - 12 - (area.x2 - area.x1) * 48 / 100 - 8) : (area.x2 - 22);
        const int sz = std::min<int>({static_cast<int>((area.x2 - area.x1) * 38 / 100), yLim - yt, xLim - xl});
        if(sz >= 72) {
            push({xl, yt, xl + sz, yt + sz});
        }
    }
    return count;
}

inline bool pointBlocked(int x, int y, const lv_area_t* clips, int clipCount)
{
    for(int ci = 0; ci < clipCount; ++ci) {
        const auto& r = clips[ci];
        if(x >= r.x1 && x <= r.x2 && y >= r.y1 && y <= r.y2) {
            return true;
        }
    }
    return false;
}

} // namespace

void Rgb565WaveformRenderer::reset()
{
    pane_count_ = 0;
    background_revision_ = 0;
    waveform_revision_ = 0;
    phosphor_axis_hash_ = 0;
    phosphor_generation_ = 0;
    env_axis_hash_ = 0;
    env_generation_ = 0;
    env_active_ = false;
    std::memset(g_env_valid, 0, sizeof(g_env_valid));
    phosphor_mode_ = PersistenceMode::Off;
    phosphor_style_ = TraceStyle::Vectors;
    phosphor_lut_intensity_ = -1;
    background_valid_ = false;
    clearPhosphor();
}

void Rgb565WaveformRenderer::clearPhosphor()
{
    if(phosphor_has_data_) {
        for(int y = 0; y < kHeight; ++y) {
            if(phosphor_row_max_[y] >= phosphor_row_min_[y]) {
                const int left = phosphor_row_min_[y];
                const int count = phosphor_row_max_[y] - left + 1;
                std::memset(&g_phosphor_map[y][left], 0, static_cast<std::size_t>(count));
            }
        }
    }
    std::fill(std::begin(phosphor_row_min_), std::end(phosphor_row_min_), static_cast<std::int16_t>(kWidth));
    std::fill(std::begin(phosphor_row_max_), std::end(phosphor_row_max_), static_cast<std::int16_t>(-1));
    phosphor_has_data_ = false;
}

void Rgb565WaveformRenderer::rebuildPhosphorLut(int intensity)
{
    if(intensity == phosphor_lut_intensity_) return;
    phosphor_lut_intensity_ = intensity;
    const unsigned scale = static_cast<unsigned>(std::clamp(intensity, 10, 100));
    constexpr unsigned kBgR = 6U;
    constexpr unsigned kBgG = 10U;
    constexpr unsigned kBgB = 13U;
    for(std::size_t ch = 0; ch < 4; ++ch) {
        const unsigned rgb = ui::channelColorValue(ch);
        const unsigned baseR = (rgb >> 16) & 0xffU;
        const unsigned baseG = (rgb >> 8) & 0xffU;
        const unsigned baseB = rgb & 0xffU;
        phosphor_lut_[ch][0] = 0U;
        for(unsigned heat = 1U; heat < 64U; ++heat) {
            unsigned r = 0U, g = 0U, b = 0U;
            if(heat <= 44U) {
                /* Cool decay tail (heat 1..20) -> vivid saturated phosphor (21..44). */
                const unsigned t = 18U + (heat * 237U) / 44U; /* 23..255 */
                r = (kBgR * (255U - t) + baseR * t) / 255U;
                g = (kBgG * (255U - t) + baseG * t) / 255U;
                b = (kBgB * (255U - t) + baseB * t) / 255U;
            } else {
                /* Incandescent digital phosphor hot-core bloom (heat 45..63 -> up to 65% white). */
                const unsigned bloom = ((heat - 44U) * 166U) / 19U; /* 0..166 */
                r = baseR + ((255U - baseR) * bloom) / 255U;
                g = baseG + ((255U - baseG) * bloom) / 255U;
                b = baseB + ((255U - baseB) * bloom) / 255U;
            }
            r = (r * scale) / 100U;
            g = (g * scale) / 100U;
            b = (b * scale) / 100U;
            phosphor_lut_[ch][heat] = packRgb565(r, g, b);
        }
    }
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

void Rgb565WaveformRenderer::decayPhosphor(std::uint16_t* framebuffer,
                                           const std::uint16_t* background,
                                           const lv_area_t* global_clips,
                                           int global_clip_count,
                                           WaveformRenderStats& stats)
{
    if(!phosphor_has_data_) return;
    /* 2-way interleaved row striping: decays every row at ~45 Hz with 2x lower DDR/L2 overhead. */
    const int phase = static_cast<int>(phosphor_decay_phase_++ & 1U);
    const bool hasClips = global_clip_count > 0;
    bool anyLive = false;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    const uint8x16_t vMask3F = vdupq_n_u8(0x3FU);
    const uint8x16_t vMaskC0 = vdupq_n_u8(0xC0U);
    const uint8x16_t vStep = vdupq_n_u8(kPhosphorDecayStep);
#endif
    for(int y = 0; y < kHeight; ++y) {
        const int rowMin = phosphor_row_min_[y];
        const int rowMax = phosphor_row_max_[y];
        if(rowMax < rowMin) continue;
        if((y & 1) != phase) {
            anyLive = true;
            continue;
        }
        std::uint8_t* const row = g_phosphor_map[y];
        std::uint16_t* const fbRow = framebuffer + static_cast<std::size_t>(y) * kWidth;
        const std::uint16_t* const bgRow = background + static_cast<std::size_t>(y) * kWidth;
        int newMin = kWidth;
        int newMax = -1;
        int x = rowMin;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        const int alignedEnd = rowMin + ((rowMax - rowMin + 1) & ~15);
        for(; x < alignedEnd; x += 16) {
            const uint8x16_t v = vld1q_u8(row + x);
            const uint64x2_t v64 = vreinterpretq_u64_u8(v);
            if((vgetq_lane_u64(v64, 0) | vgetq_lane_u64(v64, 1)) == 0ULL) {
                continue;
            }
            alignas(16) std::uint8_t oldB[16];
            alignas(16) std::uint8_t newB[16];
            vst1q_u8(oldB, v);
            const uint8x16_t heat = vandq_u8(v, vMask3F);
            const uint8x16_t nh = vqsubq_u8(heat, vStep);
            const uint8x16_t nz = vtstq_u8(nh, vMask3F);
            const uint8x16_t out = vandq_u8(vorrq_u8(vandq_u8(v, vMaskC0), nh), nz);
            vst1q_u8(row + x, out);
            vst1q_u8(newB, out);
            int dirtyLo = 16;
            int dirtyHi = -1;
            for(int k = 0; k < 16; ++k) {
                if(oldB[k] == 0U) continue;
                const int px = x + k;
                const std::uint8_t nv = newB[k];
                if(nv == 0U) {
                    if(!hasClips || !pointBlocked(px, y, global_clips, global_clip_count)) {
                        fbRow[px] = bgRow[px];
                        ++stats.restoredPixels;
                        if(k < dirtyLo) dirtyLo = k;
                        dirtyHi = k;
                    }
                } else {
                    if(px < newMin) newMin = px;
                    newMax = px;
                    if(!hasClips || !pointBlocked(px, y, global_clips, global_clip_count)) {
                        fbRow[px] = phosphor_lut_[nv >> 6][nv & 0x3FU];
                        ++stats.drawnPixels;
                        if(k < dirtyLo) dirtyLo = k;
                        dirtyHi = k;
                    }
                }
            }
            if(dirtyHi >= dirtyLo) {
                markDirty(x + dirtyLo, x + dirtyHi, y);
            }
        }
#endif
        for(; x <= rowMax; ++x) {
            const std::uint8_t v = row[x];
            if(v == 0U) continue;
            const std::uint8_t heat = v & 0x3FU;
            const std::uint8_t nh = heat > kPhosphorDecayStep ? static_cast<std::uint8_t>(heat - kPhosphorDecayStep) : 0U;
            if(nh == 0U) {
                row[x] = 0U;
                if(!hasClips || !pointBlocked(x, y, global_clips, global_clip_count)) {
                    fbRow[x] = bgRow[x];
                    markDirty(x, x, y);
                    ++stats.restoredPixels;
                }
            } else {
                const std::uint8_t nv = static_cast<std::uint8_t>((v & 0xC0U) | nh);
                row[x] = nv;
                if(x < newMin) newMin = x;
                newMax = x;
                if(!hasClips || !pointBlocked(x, y, global_clips, global_clip_count)) {
                    fbRow[x] = phosphor_lut_[nv >> 6][nh];
                    markDirty(x, x, y);
                    ++stats.drawnPixels;
                }
            }
        }
        phosphor_row_min_[y] = static_cast<std::int16_t>(newMin);
        phosphor_row_max_[y] = static_cast<std::int16_t>(newMax);
        if(newMax >= newMin) anyLive = true;
    }
    phosphor_has_data_ = anyLive;
}

void Rgb565WaveformRenderer::compositePhosphor(std::uint16_t* framebuffer,
                                               const lv_area_t* global_clips,
                                               int global_clip_count,
                                               WaveformRenderStats& stats)
{
    if(!phosphor_has_data_) return;
    for(int y = 0; y < kHeight; ++y) {
        const int rowMin = phosphor_row_min_[y];
        const int rowMax = phosphor_row_max_[y];
        if(rowMax < rowMin) continue;
        const std::uint8_t* const row = g_phosphor_map[y];
        std::uint16_t* const fbRow = framebuffer + static_cast<std::size_t>(y) * kWidth;
        int dirtyLo = kWidth;
        int dirtyHi = -1;
        for(int x = rowMin; x <= rowMax; ++x) {
            const std::uint8_t v = row[x];
            if(v == 0U) continue;
            if(pointBlocked(x, y, global_clips, global_clip_count)) continue;
            fbRow[x] = phosphor_lut_[v >> 6][v & 0x3FU];
            if(x < dirtyLo) dirtyLo = x;
            dirtyHi = x;
            ++stats.drawnPixels;
        }
        if(dirtyHi >= dirtyLo) {
            markDirty(dirtyLo, dirtyHi, y);
        }
    }
}

void Rgb565WaveformRenderer::restorePrevious(std::uint16_t* framebuffer,
                                             const std::uint16_t* background,
                                             const lv_area_t& busRibbon,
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
                const auto restore = [&](int first, int last) {
                    for(int y = first; y <= last; ++y) {
                        const auto index = static_cast<std::size_t>(y) * kWidth +
                                           static_cast<std::size_t>(x);
                        framebuffer[index] = background[index];
                        markDirty(x, x, y);
                        ++stats.restoredPixels;
                    }
                };
                // A previous trace span can cross the ribbon without writing inside it.
                if(x >= busRibbon.x1 && x <= busRibbon.x2 &&
                   span.last >= busRibbon.y1 && span.first <= busRibbon.y2) {
                    restore(span.first, busRibbon.y1 - 1);
                    restore(busRibbon.y2 + 1, span.last);
                } else {
                    restore(span.first, span.last);
                }
            }
        }
    }
}

void Rgb565WaveformRenderer::drawCurrent(const ScopeModel& model, const ScopeView& view,
                                          std::uint16_t* framebuffer,
                                          WaveformRenderStats& stats)
{
    const auto demo = model.busConfig().demo && model.busConfig().enabled ?
        model.busDemoCapture() : ExternalCaptureView{};
    const ExternalCaptureView* capture = demo.channelCount != 0u ? &demo : model.externalCapture();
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
    const auto& disp = model.displaySettings();
    const int intensity = std::clamp(disp.intensity, 0, 100);
    const bool dotsMode = disp.traceStyle == TraceStyle::Dots;
    const bool phosphorActive = disp.persistence != PersistenceMode::Off;
    if(phosphorActive) {
        rebuildPhosphorLut(intensity);
    }

    std::uint16_t colors[4]{};
    for(std::size_t channel = 0; channel < 4; ++channel) {
        colors[channel] = rgb565(ui::channelColorValue(channel), intensity);
    }

    lv_area_t global_clips[kMaxGlobalClips]{};
    const int global_clip_count = collectGlobalClips(model, view, geometry, global_clips);

    int zoom_pane = 0;
    for(int p = 0; p < geometry.count; ++p) {
        if((geometry.masks[static_cast<std::size_t>(p)] & (1U << model.selectedChannelIndex())) != 0U) {
            zoom_pane = p;
            break;
        }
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
        lv_area_t pane_clips[kMaxGlobalClips]{};
        int pane_clip_count = 0;
        for(int ci = 0; ci < global_clip_count && pane_clip_count < kMaxGlobalClips; ++ci) {
            const auto& r = global_clips[ci];
            if(r.x2 >= area.x1 && r.x1 <= area.x2 && r.y2 >= area.y1 && r.y1 <= area.y2) {
                pane_clips[pane_clip_count++] = r;
            }
        }
        const int effective_pane_bottom =
            (pane == zoom_pane && model.zoomState().active)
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
                const std::int64_t y_scale_q16 = static_cast<std::int64_t>(std::llround(y_slope * 65536.0));
                const std::int64_t y_base_q16 = static_cast<std::int64_t>(
                    std::llround((static_cast<double>(center_y) - base_divisions * px_per_div) * 65536.0)) + 32768;

                const double first_time = model.screenTimeForChannel(channel, 0.0);
                const double time_span = model.screenTimeForChannel(channel, 1.0) - first_time;
                if(time_span <= 0.0) {
                    continue;
                }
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
                const std::uint8_t chBits = static_cast<std::uint8_t>(channel << 6);
                const std::uint16_t* const lut = phosphor_lut_[channel];

                const int pane_left = area.x1;
                const int pane_right = area.x2;
                const int pane_top = area.y1;
                const int pane_bottom = effective_pane_bottom;
                pane_masks_[pane] |= 1U << channel;
                auto* spans = previous_[channel][pane];
                if(!phosphorActive) {
                    std::fill(spans + pane_left, spans + pane_right + 1, Span{});
                }

                const int colStep = dotsMode ? 3 : 1;
                const std::int64_t advance_q16 = step_q16 * colStep;
                const bool highRes = model.acquisitionMode() == AcquisitionMode::HighRes;
                const bool envMode = model.acquisitionMode() == AcquisitionMode::Envelope;
                const bool rollCyclic = (model.channelSecondsPerDivision(channel) >= 100e-3);
                const std::size_t sampleCount = source.sampleCount;
                const std::size_t rollOff = (rollCyclic && sampleCount > 0u) ? (capture->rollSampleOffset % sampleCount) : 0u;
                const std::int64_t record_q16 = static_cast<std::int64_t>(sampleCount) << 16;
                auto wrapQ16 = [&](std::int64_t q) -> std::int64_t {
                    if(record_q16 <= 0) return 0;
                    std::int64_t r = q % record_q16;
                    return r < 0 ? (r + record_q16) : r;
                };
                auto wrapIdx = [&](std::size_t idx) -> std::size_t {
                    if(rollOff == 0u && idx < sampleCount) return idx;
                    return (idx + rollOff) % sampleCount;
                };
                auto sampleAt = [&](std::size_t idx) -> std::int32_t {
                    const std::size_t wIdx = wrapIdx(idx);
                    if(!highRes || wIdx < 2 || wIdx + 2 > max_sample) {
                        return static_cast<std::int32_t>(min_samples[wIdx]);
                    }
                    return (static_cast<std::int32_t>(min_samples[wIdx - 2]) +
                            static_cast<std::int32_t>(min_samples[wIdx - 1]) * 4 +
                            static_cast<std::int32_t>(min_samples[wIdx]) * 6 +
                            static_cast<std::int32_t>(min_samples[wIdx + 1]) * 4 +
                            static_cast<std::int32_t>(min_samples[wIdx + 2]) + 8) >> 4;
                };
                auto queryDeepCyclic = [&](std::size_t first, std::size_t last) -> DeepMinMax {
                    if(rollOff == 0u && first <= last && last < sampleCount) {
                        return deepMemoryPool().queryMinMax(channel, first, last);
                    }
                    const std::size_t wf = wrapIdx(first);
                    const std::size_t wl = wrapIdx(last);
                    if(wf <= wl) {
                        return deepMemoryPool().queryMinMax(channel, wf, wl);
                    }
                    const DeepMinMax a = deepMemoryPool().queryMinMax(channel, wf, max_sample);
                    const DeepMinMax b = deepMemoryPool().queryMinMax(channel, 0u, wl);
                    return {a.lo < b.lo ? a.lo : b.lo, a.hi > b.hi ? a.hi : b.hi};
                };
                int prev_col_y = -1;
                for(int column = 0; column < width; column += colStep, pos_q16 += advance_q16) {
                    std::int64_t col_start_q16 = pos_q16;
                    std::int64_t end_q16 = pos_q16 + step_q16;
                    std::int64_t mid_q16 = (col_start_q16 + end_q16) >> 1;
                    if(rollCyclic) {
                        col_start_q16 = wrapQ16(col_start_q16);
                        end_q16 = col_start_q16 + step_q16;
                        mid_q16 = wrapQ16(mid_q16);
                    } else if(mid_q16 < 0 || mid_q16 >= max_pos_q16) {
                        prev_col_y = -1;
                        continue;
                    }
                    int top = 0;
                    int bottom = 0;
                    if(dotsMode) {
                        const std::size_t idx0 = static_cast<std::size_t>(mid_q16 >> 16);
                        const std::size_t i0 = idx0 > max_sample ? max_sample : idx0;
                        const std::size_t i1 = rollCyclic ? ((i0 + 1u) % sampleCount) : (i0 < max_sample ? i0 + 1 : max_sample);
                        const std::int64_t frac = static_cast<std::int64_t>(mid_q16 & 0xFFFF);
                        const std::int64_t v0 = sampleAt(i0);
                        const std::int64_t v1 = sampleAt(i1);
                        const std::int64_t v = v0 + (((v1 - v0) * frac) >> 16);
                        const int y = clampY(static_cast<int>((y_base_q16 + v * y_scale_q16) >> 16));
                        top = y - 1 > pane_top ? y - 1 : pane_top;
                        bottom = y + 1 < pane_bottom ? y + 1 : pane_bottom;
                    } else if(step_q16 < 65536 && max_samples == nullptr) {
                        /* Fast timebase (<= 50 ns/div, >= 2 px/sample): 8-tap Q14 Lanczos-4 sinc(x)
                           reconstruction; otherwise 64-bit safe Q16 linear interpolation. */
                        std::int64_t v = 0;
                        if(!highRes && !rollCyclic && rollOff == 0u && step_q16 <= 32768 &&
                           model.secondsPerDivision() <= 50e-9 && source.sampleCount >= 8u) {
                            v = dsp::sampleSinc8Q14(min_samples, source.sampleCount, mid_q16);
                        } else {
                            const std::size_t idx0 = static_cast<std::size_t>(mid_q16 >> 16);
                            const std::size_t i0 = idx0 > max_sample ? max_sample : idx0;
                            const std::size_t i1 = rollCyclic ? ((i0 + 1u) % sampleCount) : (i0 < max_sample ? i0 + 1 : max_sample);
                            const std::int64_t frac = static_cast<std::int64_t>(mid_q16 & 0xFFFF);
                            const std::int64_t v0 = sampleAt(i0);
                            const std::int64_t v1 = sampleAt(i1);
                            v = v0 + (((v1 - v0) * frac) >> 16);
                        }
                        const int y = clampY(static_cast<int>((y_base_q16 + v * y_scale_q16) >> 16));
                        const int yPrev = prev_col_y >= 0 ? prev_col_y : y;
                        prev_col_y = y;
                        top = y < yPrev ? y : yPrev;
                        bottom = y < yPrev ? yPrev : y;
                        top = top - 1 > pane_top ? top - 1 : pane_top;
                        bottom = bottom + 1 < pane_bottom ? bottom + 1 : pane_bottom;
                    } else {
                        std::size_t begin = col_start_q16 > 0 ? static_cast<std::size_t>(col_start_q16 >> 16) : 0u;
                        std::size_t finish = end_q16 > 0 ? static_cast<std::size_t>(end_q16 >> 16) : 0u;
                        if(!rollCyclic) {
                            if(begin > max_sample) begin = max_sample;
                            if(finish > max_sample) finish = max_sample;
                        } else if(finish - begin >= sampleCount) {
                            begin = 0u;
                            finish = max_sample;
                        }
                        if(finish < begin) {
                            begin = static_cast<std::size_t>(mid_q16 >> 16);
                            if(begin > max_sample) begin = max_sample;
                            finish = begin;
                        }
                        std::int64_t min_code = 0;
                        std::int64_t max_code = 0;
                        if(max_samples == nullptr && (finish - begin) >= 8u &&
                           deepMemoryPool().ownsChannelPointer(channel, min_samples)) {
                            if(highRes) {
                                /* High Res boxcar average across 8 evenly spaced filtered taps in the bin. */
                                std::int64_t acc = 0;
                                const std::size_t span = finish - begin;
                                for(std::size_t k = 0; k < 8u; ++k) {
                                    acc += sampleAt(begin + (span * k) / 7u);
                                }
                                min_code = max_code = (acc + 4) >> 3;
                            } else {
                                const DeepMinMax mm = queryDeepCyclic(begin, finish);
                                min_code = mm.lo;
                                max_code = mm.hi;
                            }
                        } else if(max_samples == nullptr) {
                            min_code = sampleAt(begin);
                            max_code = min_code;
                            for(std::size_t sample = begin + 1; sample <= finish; ++sample) {
                                const std::int32_t v = sampleAt(sample);
                                if(v < min_code) min_code = v;
                                if(v > max_code) max_code = v;
                            }
                        } else {
                            min_code = min_samples[wrapIdx(begin)];
                            max_code = max_samples[wrapIdx(begin)];
                            for(std::size_t sample = begin + 1; sample <= finish; ++sample) {
                                const std::size_t ws = wrapIdx(sample);
                                const std::int32_t lo = min_samples[ws];
                                const std::int32_t hi = max_samples[ws];
                                if(lo < min_code) min_code = lo;
                                if(hi > max_code) max_code = hi;
                            }
                        }
                        const int y0 = clampY(static_cast<int>((y_base_q16 + min_code * y_scale_q16) >> 16));
                        const int y1 = clampY(static_cast<int>((y_base_q16 + max_code * y_scale_q16) >> 16));
                        top = y0 < y1 ? y0 : y1;
                        bottom = y0 < y1 ? y1 : y0;
                        top = top - 1 > pane_top ? top - 1 : pane_top;
                        bottom = bottom + 1 < pane_bottom ? bottom + 1 : pane_bottom;
                        prev_col_y = (y0 + y1) >> 1;
                    }
                    const int x = pane_left + column;
                    if(envMode && x >= 0 && x < kWidth) {
                        if(g_env_valid[channel][pane][x] == 0U) {
                            g_env_min_y[channel][pane][x] = static_cast<std::int16_t>(top);
                            g_env_max_y[channel][pane][x] = static_cast<std::int16_t>(bottom);
                            g_env_valid[channel][pane][x] = 1U;
                        } else if(model.isRunning()) {
                            if(top < g_env_min_y[channel][pane][x]) {
                                g_env_min_y[channel][pane][x] = static_cast<std::int16_t>(top);
                            }
                            if(bottom > g_env_max_y[channel][pane][x]) {
                                g_env_max_y[channel][pane][x] = static_cast<std::int16_t>(bottom);
                            }
                        }
                        top = std::max<int>(pane_top, g_env_min_y[channel][pane][x]);
                        bottom = std::min<int>(pane_bottom, g_env_max_y[channel][pane][x]);
                    }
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
                    const int dx = right - x;
                    auto offset = static_cast<std::size_t>(top) * kWidth + static_cast<std::size_t>(x);

                    if(!phosphorActive) {
                        auto& span = spans[x];
                        span.first = static_cast<std::int16_t>(span.first < 0 ? top :
                            std::min<int>(span.first, top));
                        span.last = static_cast<std::int16_t>(std::max<int>(span.last, bottom));
                        if(right != x) {
                            spans[right] = {static_cast<std::int16_t>(top),
                                            static_cast<std::int16_t>(bottom)};
                        }
                        if(!has_col_clip) {
                            for(int y = top; y <= bottom; ++y, offset += kWidth) {
                                framebuffer[offset] = color;
                                framebuffer[offset + static_cast<std::size_t>(dx)] = color;
                                markDirty(x, right, y);
                            }
                            stats.drawnPixels += (bottom - top + 1) * (dx + 1);
                        } else {
                            for(int y = top; y <= bottom; ++y, offset += kWidth) {
                                if(pointBlocked(x, y, pane_clips, pane_clip_count)) continue;
                                framebuffer[offset] = color;
                                framebuffer[offset + static_cast<std::size_t>(dx)] = color;
                                markDirty(x, right, y);
                                stats.drawnPixels += (dx + 1);
                            }
                        }
                    } else {
                        phosphor_has_data_ = true;
                        for(int y = top; y <= bottom; ++y, offset += kWidth) {
                            if(has_col_clip && pointBlocked(x, y, pane_clips, pane_clip_count)) continue;
                            auto hitPixel = [&](int px, std::size_t idx) {
                                std::uint8_t& cell = g_phosphor_map[y][px];
                                const std::uint8_t prev = cell;
                                unsigned heat = kPhosphorHitBoost;
                                if(prev != 0U && (prev & 0xC0U) == chBits) {
                                    heat = std::min<unsigned>(63U, (prev & 0x3FU) + kPhosphorHitBoost);
                                }
                                cell = static_cast<std::uint8_t>(chBits | heat);
                                framebuffer[idx] = lut[heat];
                            };
                            hitPixel(x, offset);
                            if(dx != 0) hitPixel(right, offset + static_cast<std::size_t>(dx));
                            if(x < phosphor_row_min_[y]) phosphor_row_min_[y] = static_cast<std::int16_t>(x);
                            if(right > phosphor_row_max_[y]) phosphor_row_max_[y] = static_cast<std::int16_t>(right);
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

    const auto& disp = model.displaySettings();
    const DiagramGeometry geometry = view.diagramGeometry();
    const std::uint64_t axisHash = computeAxisHash(model, geometry);
    const bool envActive = model.acquisitionMode() == AcquisitionMode::Envelope;
    if(!envActive || !env_active_ || axisHash != env_axis_hash_ ||
       model.persistenceGeneration() != env_generation_) {
        if(env_active_ || envActive) {
            std::memset(g_env_valid, 0, sizeof(g_env_valid));
        }
        env_active_ = envActive;
        env_axis_hash_ = axisHash;
        env_generation_ = model.persistenceGeneration();
    }
    const bool phosphorActive = disp.persistence != PersistenceMode::Off;
    const bool phosphorReset = !phosphorActive ||
                               axisHash != phosphor_axis_hash_ ||
                               disp.persistence != phosphor_mode_ ||
                               disp.traceStyle != phosphor_style_ ||
                               model.persistenceGeneration() != phosphor_generation_;
    const bool bgChanged = !background_valid_ || fullDiagramRedraw || model.revision() != background_revision_;
    if(phosphorReset) {
        if(!bgChanged && phosphor_has_data_ && background_valid_) {
            for(int y = 0; y < kHeight; ++y) {
                const int rmin = phosphor_row_min_[y];
                const int rmax = phosphor_row_max_[y];
                if(rmax < rmin) continue;
                std::uint16_t* const fbRow = framebuffer + static_cast<std::size_t>(y) * kWidth;
                const std::uint16_t* const bgRow = background + static_cast<std::size_t>(y) * kWidth;
                for(int x = rmin; x <= rmax; ++x) {
                    if(g_phosphor_map[y][x] != 0U) {
                        fbRow[x] = bgRow[x];
                        ++stats.restoredPixels;
                    }
                }
                markDirty(rmin, rmax, y);
            }
        }
        clearPhosphor();
        phosphor_axis_hash_ = axisHash;
        phosphor_mode_ = disp.persistence;
        phosphor_style_ = disp.traceStyle;
        phosphor_generation_ = model.persistenceGeneration();
    }

    lv_area_t global_clips[kMaxGlobalClips]{};
    const int global_clip_count = collectGlobalClips(model, view, geometry, global_clips);
    const bool waveformChanged = (model.waveformRevision() != waveform_revision_);
    if(bgChanged) {
        cacheBackground(framebuffer, background, model.revision());
        stats.copiedBackground = true;
        if(phosphorActive && phosphor_has_data_) {
            rebuildPhosphorLut(std::clamp(disp.intensity, 0, 100));
            compositePhosphor(framebuffer, global_clips, global_clip_count, stats);
        }
    } else if(!phosphorActive) {
        const auto ribbon = view.busRibbonArea(geometry);
        const auto busRibbon = ribbon.x1 <= ribbon.x2 ?
            ui::pixelArea(ribbon.x1, ribbon.y1, ribbon.x2, ribbon.y2) : ribbon;
        restorePrevious(framebuffer, background, busRibbon, stats);
    } else if(disp.persistence == PersistenceMode::Short && waveformChanged) {
        rebuildPhosphorLut(std::clamp(disp.intensity, 0, 100));
        decayPhosphor(framebuffer, background, global_clips, global_clip_count, stats);
    }

    if(!phosphorActive || phosphorReset || waveformChanged) {
        drawCurrent(model, view, framebuffer, stats);
    }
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
