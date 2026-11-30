#include "scope_view.hpp"

#include <algorithm>
#include <cmath>
#include <string>

#include "ui_draw.hpp"
#include "waveform_raster.hpp"

namespace freescope {
using namespace ui;

namespace {

int divisionToY(const lv_area_t& a, double divisions)
{
    const double h = a.y2 - a.y1 + 1;
    return static_cast<int>(std::lround(a.y1 + h / 2.0 - divisions * h / 10.0));
}

struct TraceSamples {
    const ScopeModel& model;
    std::size_t channel;
    double firstTime;
    double timeSpan;
    double height;
};

double traceRow(const void* context, double fraction)
{
    const auto& trace = *static_cast<const TraceSamples*>(context);
    const double volts = trace.model.sampleVoltage(trace.channel, trace.firstTime + fraction * trace.timeSpan);
    const double row = (0.5 - trace.model.displayDivisions(trace.channel, volts) * 0.1) * trace.height;
    const double inset = std::min(1.0, trace.height / 2.0);
    return std::clamp(row, inset, trace.height - inset);
}

void drawFlag(lv_layer_t* layer, int x, int y, bool pointRight, std::string_view label,
              lv_color_t color)
{
    constexpr int w = 34;
    constexpr int h = 20;
    const int x1 = pointRight ? x : x - w;
    fillRect(layer, x1, y - h / 2, x1 + w - 1, y + h / 2, color);
    const int tipX = pointRight ? x1 + w + 9 : x1 - 9;
    const int baseX = pointRight ? x1 + w - 1 : x1;
    fillTriangle(layer, baseX, y - h / 2, baseX, y + h / 2, tipX, y, color);
    drawText(layer, label, x1, y - 11, w, font(FontSize::Tiny), hex(0x000000), LV_TEXT_ALIGN_CENTER);
}

} // namespace

void ScopeView::prepareTraces(const DiagramGeometry& geometry)
{
    if(traceRevision_ == model_.revision() && traceWaveformRevision_ == model_.waveformRevision() &&
       traceGeometry_.count == geometry.count && traceGeometry_.splitX == geometry.splitX &&
       traceGeometry_.splitY == geometry.splitY && traceGeometry_.bounds.y2 == geometry.bounds.y2) {
        return;
    }
    traceRevision_ = model_.revision();
    traceWaveformRevision_ = model_.waveformRevision();
    traceGeometry_ = geometry;

    std::size_t offset = 0;
    const double t0 = model_.screenTime(0.0);
    const double span = model_.screenTime(1.0) - t0;
    for(int slot = 0; slot < geometry.count; ++slot) {
        const auto index = static_cast<std::size_t>(slot);
        const auto& a = geometry.areas[index];
        const auto area = pixelArea(a.x1, a.y1, a.x2, a.y2);
        const int width = lv_area_get_width(&area);
        const int height = lv_area_get_height(&area);
        const auto count = static_cast<std::size_t>(width) * height;
        auto& descriptor = traceImages_[index];
        descriptor = {};
        const auto mask = geometry.masks[index];
        if(mask == 0 || count > tracePixels_.size() - offset) {
            continue;
        }
        waveform::Image image{tracePixels_.data() + offset, count, width, height};
        waveform::clear(image);
        for(int pass = 0; pass < 2; ++pass) {
            for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
                const bool selected = ch == model_.selectedChannelIndex();
                if((mask & (1U << ch)) == 0U || !model_.channels()[ch].enabled ||
                   static_cast<int>(selected) != pass) {
                    continue;
                }
                const auto color = channelColor(ch);
                const std::uint32_t rgb = (static_cast<std::uint32_t>(color.red) << 16) |
                                          (static_cast<std::uint32_t>(color.green) << 8) | color.blue;
                const TraceSamples samples{model_, ch, t0, span, static_cast<double>(height)};
                waveform::rasterize(image, traceRow, &samples, rgb, scale.stroke(2));
            }
        }
        descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
        descriptor.header.cf = LV_COLOR_FORMAT_ARGB8888;
        descriptor.header.w = static_cast<std::uint16_t>(width);
        descriptor.header.h = static_cast<std::uint16_t>(height);
        descriptor.header.stride = static_cast<std::uint16_t>(width * 4);
        descriptor.data_size = static_cast<std::uint32_t>(count * sizeof(std::uint32_t));
        descriptor.data = reinterpret_cast<const std::uint8_t*>(image.pixels);
        offset += count;
    }
}

void ScopeView::drawTraces(lv_layer_t* layer, int slot)
{
    const auto index = static_cast<std::size_t>(slot);
    const auto& image = traceImages_[index];
    if(image.data == nullptr) {
        return;
    }
    const auto& a = traceGeometry_.areas[index];
    const auto area = pixelArea(a.x1, a.y1, a.x2, a.y2);
    const auto& clip = layer->_clip_area;
    if(area.x2 < clip.x1 || area.x1 > clip.x2 || area.y2 < clip.y1 || area.y1 > clip.y2) {
        return;
    }
    lv_draw_image_dsc_t descriptor;
    lv_draw_image_dsc_init(&descriptor);
    descriptor.base.obj = measuredDrawObject;
    descriptor.src = &image;
    lv_draw_image(layer, &descriptor, &area);
}

void ScopeView::drawMarkers(lv_layer_t* layer, const lv_area_t& a, std::uint32_t mask)
{
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        if((mask & (1U << ch)) == 0U || !model_.channels()[ch].enabled) {
            continue;
        }
        const int y = std::clamp(divisionToY(a, model_.displayDivisions(ch, 0.0)), a.y1 + 12, a.y2 - 12);
        drawLine(layer, a.x1, y, a.x2, y, channelColor(ch), 1, LV_OPA_50, 4, 8);
        drawFlag(layer, a.x1, y, true, "C" + std::to_string(ch + 1), channelColor(ch));
    }

    const std::size_t source = model_.triggerSource();
    if(source < kChannelCount && (mask & (1U << source)) != 0U) {
        const int y = std::clamp(
            divisionToY(a, model_.displayDivisions(source, model_.triggerLevelVolts())),
            a.y1 + 12, a.y2 - 12);
        if(model_.menuOpen() && model_.page() == MenuPage::Trigger) {
            drawLine(layer, a.x1, y, a.x2, y, triggerCyan(), 1, LV_OPA_COVER, 8, 6);
        }
        drawFlag(layer, a.x2 - 12, y, false, "T", triggerCyan());
    }

    const double t0 = model_.screenTime(0.0);
    const double t1 = model_.screenTime(1.0);
    if(t1 > t0) {
        const double f = (0.0 - t0) / (t1 - t0);
        if(f >= 0.0 && f <= 1.0) {
            const int x = a.x1 + static_cast<int>(std::lround(f * (a.x2 - a.x1)));
            fillTriangle(layer, x - 11, a.y1 + 1, x + 11, a.y1 + 1, x, a.y1 + 15, triggerCyan());
        }
    }
}

void ScopeView::drawOverlays(lv_layer_t* layer, const DiagramGeometry& g)
{
    int pane = 0;
    for(int slot = 0; slot < g.count; ++slot) {
        if((g.masks[static_cast<std::size_t>(slot)] & (1U << model_.selectedChannelIndex())) != 0U) {
            pane = slot;
            break;
        }
    }
    const lv_area_t& a = g.areas[static_cast<std::size_t>(pane)];
    const int w = a.x2 - a.x1;

    if(model_.cursorsEnabled()) {
        const double fractions[2] = {model_.cursorOneFraction(), model_.cursorTwoFraction()};
        for(int i = 0; i < 2; ++i) {
            const int x = a.x1 + static_cast<int>(fractions[i] * w);
            drawLine(layer, x, a.y1, x, a.y2, cursorSteel(), 2, LV_OPA_COVER, 10, 8);
            drawText(layer, i == 0 ? "X1" : "X2", x + 6, a.y1 + 40, 40, font(FontSize::Tiny), cursorSteel());
        }
    }

    const ZoomState zoom = model_.zoomState();
    if(zoom.active) {
        const int half = static_cast<int>(zoom.widthFraction * w / 2);
        const int cx = a.x1 + static_cast<int>(zoom.centerFraction * w);
        fillRect(layer, cx - half, a.y1, cx + half, a.y2, cursorSteel(), LV_OPA_20);
        drawLine(layer, cx - half, a.y1, cx - half, a.y2, cursorSteel(), 2);
        drawLine(layer, cx + half, a.y1, cx + half, a.y2, cursorSteel(), 2);
        drawText(layer, "Zoom", cx - half + 6, a.y1 + 40, 80, font(FontSize::Tiny), cursorSteel());
    }

    if(model_.spectrumEnabled()) {
        const int iw = (a.x2 - a.x1) * 36 / 100;
        const int ih = (a.y2 - a.y1) * 34 / 100;
        const int right = a.x2 - 12;
        const int top = a.y1 + 44;
        fillRect(layer, right - iw, top, right, top + ih, hex(0x050A0D), LV_OPA_90);
        strokeRect(layer, right - iw, top, right, top + ih, seam(), 1);
        const double fundamental = std::clamp(model_.selectedChannel().frequencyHz / 5.0e6, 0.02, 0.9) * 36;
        for(int bin = 1; bin <= 36; ++bin) {
            const int d = std::abs(bin - static_cast<int>(std::lround(fundamental)));
            const double amp = d == 0 ? 0.92 : (d % 2 == 0 && d < 18 ? 0.16 / d : 0.045);
            const int x = right - iw + 14 + (bin - 1) * (iw - 28) / 36;
            const int bh = static_cast<int>(amp * (ih - 40));
            fillRect(layer, x, top + ih - 14 - bh, x + 4, top + ih - 14,
                     channelColor(model_.selectedChannelIndex()), LV_OPA_90);
        }
        drawText(layer, "Spectrum (simulated)", right - iw + 10, top + 4, iw - 20, font(FontSize::Tiny),
                 textSecondary());
    }
}

void ScopeView::drawDropPreview(lv_layer_t* layer, const DiagramGeometry& g)
{
    if(drag_ != DragChannelCard || !dragMoved_) {
        return;
    }
    if(dropPane_ >= 0 && dropPane_ < g.count) {
        const lv_area_t& a = g.areas[static_cast<std::size_t>(dropPane_)];
        const int w = a.x2 - a.x1;
        const int h = a.y2 - a.y1;
        lv_area_t r = a;
        switch(dropZone_) {
            case DropZone::Left: r.x2 = a.x1 + w / 3; break;
            case DropZone::Right: r.x1 = a.x2 - w / 3; break;
            case DropZone::Above: r.y2 = a.y1 + h / 3; break;
            case DropZone::Below: r.y1 = a.y2 - h / 3; break;
            case DropZone::Overlay: break;
        }
        fillRect(layer, r.x1, r.y1, r.x2, r.y2, accent(), LV_OPA_30);
        strokeRect(layer, r.x1, r.y1, r.x2, r.y2, accent(), 3);
    }
    const lv_color_t color = channelColor(static_cast<std::size_t>(std::max(0, dragChannel_)));
    fillRect(layer, dragNow_.x - 40, dragNow_.y - 14, dragNow_.x + 40, dragNow_.y + 14, color, LV_OPA_80);
    drawText(layer, "C" + std::to_string(dragChannel_ + 1), dragNow_.x - 40, dragNow_.y - 10, 80,
             font(FontSize::Small, true), hex(0x000000), LV_TEXT_ALIGN_CENTER);
}

} // namespace freescope
