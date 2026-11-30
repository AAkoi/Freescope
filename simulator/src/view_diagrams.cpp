#include "scope_view.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "ui_draw.hpp"

namespace freescope {
using namespace ui;

namespace {

std::size_t primaryChannel(const ScopeModel& model, std::uint32_t mask)
{
    const std::size_t selected = model.selectedChannelIndex();
    if((mask & (1U << selected)) != 0U) {
        return selected;
    }
    for(std::size_t i = 0; i < kChannelCount; ++i) {
        if((mask & (1U << i)) != 0U) {
            return i;
        }
    }
    return selected;
}

} // namespace

int ScopeView::resultTableHeight() const
{
    return model_.resultTable().visible ? kResultTableH : 0;
}

DiagramGeometry ScopeView::computeGeometry() const
{
    DiagramGeometry g;
    const auto& sets = model_.diagramSets();
    const std::size_t index = std::min(model_.activeDiagramSet(), sets.empty() ? 0 : sets.size() - 1);
    const std::size_t maskCount = sets.empty() ? 0 : std::min<std::size_t>(sets[index].masks.size(), 4);
    for(std::size_t i = 0; i < maskCount; ++i) {
        g.masks[i] = sets[index].masks[i];
    }
    g.count = static_cast<int>(std::max<std::size_t>(1, maskCount));
    g.bounds = {0, kDiagramY, kScreenW - 1, kDiagramY + kDiagramH - 1 - resultTableHeight()};
    const lv_area_t& b = g.bounds;
    g.splitX = b.x1 + static_cast<int>(std::lround((b.x2 - b.x1) * verticalSplit_));
    g.splitY = b.y1 + static_cast<int>(std::lround((b.y2 - b.y1) * horizontalSplit_));
    const int h = kGapSeam / 2;
    const lv_area_t left{b.x1, b.y1, g.splitX - h - 1, b.y2};
    const lv_area_t right{g.splitX + h, b.y1, b.x2, b.y2};
    switch(g.count) {
        case 1:
            g.areas[0] = b;
            break;
        case 2:
            g.areas = {left, right, {}, {}};
            break;
        case 3:
            g.areas = {lv_area_t{left.x1, left.y1, left.x2, g.splitY - h - 1},
                       lv_area_t{left.x1, g.splitY + h, left.x2, left.y2}, right, {}};
            break;
        default:
            g.areas = {lv_area_t{left.x1, left.y1, left.x2, g.splitY - h - 1},
                       lv_area_t{left.x1, g.splitY + h, left.x2, left.y2},
                       lv_area_t{right.x1, right.y1, right.x2, g.splitY - h - 1},
                       lv_area_t{right.x1, g.splitY + h, right.x2, right.y2}};
            break;
    }
    return g;
}

void ScopeView::drawDiagrams(lv_layer_t* layer)
{
    diagramHits_.clear();
    const DiagramGeometry g = computeGeometry();
    prepareTraces(g);
    fillRect(layer, g.bounds.x1, g.bounds.y1, g.bounds.x2, g.bounds.y2, seam());
    for(int slot = 0; slot < g.count; ++slot) {
        drawDiagramPane(layer, g, slot);
    }
    drawOverlays(layer, g);
    drawTabs(layer, g);
    drawDropPreview(layer, g);
    drawResultTable(layer);
}

void ScopeView::drawDiagramPane(lv_layer_t* layer, const DiagramGeometry& g, int slot)
{
    const lv_area_t& a = g.areas[static_cast<std::size_t>(slot)];
    const std::uint32_t mask = g.masks[static_cast<std::size_t>(slot)];
    const int w = a.x2 - a.x1 + 1;
    const int h = a.y2 - a.y1 + 1;
    fillRect(layer, a.x1, a.y1, a.x2, a.y2, hex(0x000000));

    for(int i = 1; i < 10; ++i) {
        const int x = a.x1 + i * w / 10;
        const int y = a.y1 + i * h / 10;
        if(i != 5) {
            /* Grid intensity from the display settings scales the dot opacity. */
            const lv_opa_t dotOpacity =
                static_cast<lv_opa_t>(30 + std::clamp(model_.displaySettings().gridIntensity, 0, 100) * 225 / 100);
            drawLine(layer, x, a.y1, x, a.y2, gridDot(), 1, dotOpacity, 2, 6);
            drawLine(layer, a.x1, y, a.x2, y, gridDot(), 1, dotOpacity, 2, 6);
        }
    }
    const int cx = a.x1 + w / 2;
    const int cy = a.y1 + h / 2;
    drawLine(layer, cx, a.y1, cx, a.y2, gridAxis(), 1);
    drawLine(layer, a.x1, cy, a.x2, cy, gridAxis(), 1);
    for(int i = 1; i < 50; ++i) {
        const int tx = a.x1 + i * w / 50;
        const int ty = a.y1 + i * h / 50;
        drawLine(layer, tx, cy - 4, tx, cy + 4, gridAxis(), 1);
        drawLine(layer, cx - 4, ty, cx + 4, ty, gridAxis(), 1);
    }

    const std::size_t primary = primaryChannel(model_, mask);
    const lv_color_t ink = mask != 0U ? channelColor(primary) : textSecondary();
    const lv_font_t* tiny = font(FontSize::Tiny);
    for(int j = 0; j <= 10; ++j) {
        const int y = std::clamp(a.y1 + j * h / 10 - 10, a.y1 + 2, a.y2 - 24);
        drawText(layer, model_.verticalTickLabel(primary, 5 - j), a.x1 + 8, y, kAxisGutter, tiny, ink);
    }
    for(int i = 1; i < 10; ++i) {
        drawText(layer, model_.horizontalTickLabel(i), a.x1 + i * w / 10 - 50, a.y2 - 24, 100, tiny,
                 ink, LV_TEXT_ALIGN_CENTER);
    }

    drawTraces(layer, slot);
    drawMarkers(layer, a, mask);

    /* Zoom pane: DESIGN §7 item 7.  When zoom is active the first pane gives
       up its lower strip to a magnified copy of the selected window, framed in
       Pale Steel with corner grips.  The trace is re-rasterised against
       zoomScreenTime(), so the zoomed view is real data, not a stretched blit. */
    if(slot == 0 && model_.zoomState().active) {
        const ZoomState zoom = model_.zoomState();
        const int paneH = (a.y2 - a.y1) * 30 / 100;
        lv_area_t z{a.x1, a.y2 - paneH, a.x2, a.y2};
        fillRect(layer, z.x1, z.y1, z.x2, z.y2, hex(0x000000));
        const int zw = z.x2 - z.x1;
        const int zh = z.y2 - z.y1;
        for(int i = 1; i < 10; ++i) {
            const int x = z.x1 + i * zw / 10;
            const int y = z.y1 + i * zh / 10;
            if(i != 5) {
                drawLine(layer, x, z.y1, x, z.y2, gridDot(), 1, LV_OPA_COVER, 2, 6);
                drawLine(layer, z.x1, y, z.x2, y, gridDot(), 1, LV_OPA_COVER, 2, 6);
            }
        }
        strokeRect(layer, z.x1, z.y1, z.x2, z.y2, cursorSteel(), 2);
        /* Corner grips. */
        for(int corner = 0; corner < 4; ++corner) {
            const int gx = (corner & 1) == 0 ? z.x1 : z.x2;
            const int gy = (corner & 2) == 0 ? z.y1 : z.y2;
            fillRect(layer, gx - 3, gy - 3, gx + 3, gy + 3, cursorSteel());
        }
        const std::size_t zoomChannel = primaryChannel(model_, mask);
        /* Magnify the visible window: the zoom pane spans the selected
           widthFraction of the main trace, so it always shows fewer cycles. */
        const double mainT0 = model_.screenTime(0.0);
        const double mainSpan = model_.screenTime(1.0) - mainT0;
        const double windowSpan = mainSpan * std::max(0.02, zoom.widthFraction);
        const double zT0 = mainT0 + (zoom.centerFraction * mainSpan - windowSpan * 0.5);
        const double rows = static_cast<double>(zh);
        for(std::uint32_t ch = 0; ch < kChannelCount; ++ch) {
            if((mask & (1U << ch)) == 0U || !model_.channels()[ch].enabled) {
                continue;
            }
            const lv_color_t color = channelColor(ch);
            const std::uint32_t rgb = (static_cast<std::uint32_t>(color.red) << 16) |
                                      (static_cast<std::uint32_t>(color.green) << 8) | color.blue;
            int previousX = -1;
            int previousY = 0;
            for(int px = 0; px <= zw; px += 2) {
                const double fraction = static_cast<double>(px) / static_cast<double>(zw);
                const double volts = model_.sampleVoltage(ch, zT0 + fraction * windowSpan);
                const double row = (0.5 - model_.displayDivisions(ch, volts) * 0.1) * rows;
                const int y = z.y1 + static_cast<int>(std::clamp(row, 2.0, rows - 2.0));
                const int x = z.x1 + px;
                if(previousX >= 0) {
                    drawLine(layer, previousX, previousY, x, y, color, 2);
                }
                previousX = x;
                previousY = y;
            }
        }
        const double spanNs = windowSpan * 1.0e9;
        char label[48];
        std::snprintf(label, sizeof(label), "Zoom  %.1f ns/div  C%u",
                      spanNs / 10.0, static_cast<unsigned>(zoomChannel + 1));
        drawText(layer, label, z.x1 + 8, z.y1 + 3, 240, font(FontSize::Tiny), cursorSteel());
    }

    /* SmartGrid grip on the seam to the right of this pane. */
    if(slot == 0 && g.count > 1) {
        const int gy = (g.count >= 3 ? a.y1 + (a.y2 - a.y1) / 2 : g.bounds.y1 + (g.bounds.y2 - g.bounds.y1) / 2);
        fillRect(layer, g.splitX - 2, gy - 22, g.splitX + 1, gy + 22, gridAxis());
    }
}

void ScopeView::drawTabs(lv_layer_t* layer, const DiagramGeometry& g)
{
    const auto& sets = model_.diagramSets();
    const std::size_t active = model_.activeDiagramSet();
    int x = g.areas[0].x1 + kAxisGutter + 12;
    const int y = g.areas[0].y1 + 4;
    for(std::size_t i = 0; i < sets.size(); ++i) {
        const bool on = i == active;
        const bool closable = sets.size() > 1;
        const int width = textWidth(sets[i].name, font(FontSize::Small)) + 36 + (closable ? 34 : 0);
        fillRect(layer, x, y, x + width - 1, y + kTabH - 1, on ? slateSteel() : duskSlate());
        if(on) {
            fillRect(layer, x, y + kTabH - 3, x + width - 1, y + kTabH - 1, accent());
        }
        drawText(layer, sets[i].name, x + 18, y + 4, width - 36, font(FontSize::Small),
                 textPrimary());
        diagramHits_.push_back({{x, y, x + width - 1 - (closable ? 34 : 0), y + kTabH - 1}, 1,
                                static_cast<int>(i), 0});
        if(closable) {
            drawIcon(layer, Icon::Close, x + width - 20, y + kTabH / 2, textSecondary(), 0.5);
            diagramHits_.push_back({{x + width - 36, y, x + width - 1, y + kTabH - 1}, 2,
                                    static_cast<int>(i), 0});
        }
        x += width + 2;
    }
    fillRect(layer, x, y, x + 40, y + kTabH - 1, duskSlate());
    drawLine(layer, x + 12, y + kTabH / 2, x + 28, y + kTabH / 2, textPrimary(), 2);
    drawLine(layer, x + 20, y + kTabH / 2 - 8, x + 20, y + kTabH / 2 + 8, textPrimary(), 2);
    diagramHits_.push_back({{x, y, x + 40, y + kTabH - 1}, 3, 0, 0});
}

void ScopeView::drawResultTable(lv_layer_t* layer)
{
    const auto& table = model_.resultTable();
    if(!table.visible) {
        return;
    }
    constexpr int kStrip = kResultTabH;
    const int top = kDiagramY + kDiagramH - kResultTableH;
    fillRect(layer, 0, top, kScreenW - 1, kSignalBarY - 1, resultBlack());
    fillRect(layer, 0, top, kScreenW - 1, top + kStrip - 1, duskSlate());

    /* Measure / Statistics tabs.  Both sheets are derived from the same
       per-measurement samples the model already keeps: Measure shows the
       instantaneous values, Statistics averages that sheet over successive
       frames.  The selected tab lives in the view; the model supplies data. */
    constexpr int firstTabW = kResultTab1W;
    constexpr int secondTabW = kResultTab2W;
    fillRect(layer, 0, top, firstTabW - 1, top + kStrip - 1,
             statisticsTab_ ? duskSlate() : slateSteel());
    fillRect(layer, firstTabW, top, firstTabW + secondTabW - 1, top + kStrip - 1,
             statisticsTab_ ? slateSteel() : duskSlate());
    fillRect(layer, statisticsTab_ ? firstTabW : 0, top + kStrip - 2,
             (statisticsTab_ ? firstTabW : 0) + (statisticsTab_ ? secondTabW : firstTabW) - 1,
             top + kStrip - 1, accent());
    drawText(layer, "Measure", 0, top + 3, firstTabW, font(FontSize::Small),
             statisticsTab_ ? textSecondary() : textPrimary(), LV_TEXT_ALIGN_CENTER);
    drawText(layer, "Statistics", firstTabW, top + 3, secondTabW, font(FontSize::Small),
             statisticsTab_ ? textPrimary() : textSecondary(), LV_TEXT_ALIGN_CENTER);

    int x = 16;
    for(const auto& cell : table.cells) {
        if(x > kScreenW - 260) {
            break;
        }
        drawText(layer, cell.first.view(), x, top + kStrip + 14, 90, font(FontSize::Small), textSecondary());
        /* Invalid readings are drawn as --- in Fog, never as the word Invalid. */
        const std::string_view value = cell.second.view();
        const bool invalid = value.empty() || value == "Invalid";
        drawText(layer, invalid ? "---" : value, x + 90, top + kStrip + 14, 150,
                 font(FontSize::Small, true), invalid ? textDisabled() : textPrimary(),
                 LV_TEXT_ALIGN_RIGHT);
        x += 270;
    }
}

} // namespace freescope
