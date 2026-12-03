#include "scope_view.hpp"

#include "scope_format.hpp"
#include "ui_draw.hpp"
#include "ui_i18n.hpp"

#include <algorithm>

namespace freescope {
using namespace ui;

void ScopeView::drawBusTable(lv_layer_t* layer)
{
    if(!model_.busConfig().enabled) return;
    const bool zh = model_.isChinese();
    const auto area = busTableArea();
    const int top = area.y1;
    const int right = model_.menuOpen() ? kDialogArea.x1 - 1 : area.x2;
    const int titleBottom = top + kResultTabH - 1;
    const auto page = model_.busEventPage();
    const auto pages = model_.busEventPageCount();
    fillRect(layer, area.x1, top, area.x2, area.y2, resultBlack());
    fillRect(layer, area.x1, top, area.x2, titleBottom, duskSlate());
    drawText(layer, i18n::tr("Bus Events", zh), 16, top + 12, 170, font(FontSize::Small), textPrimary());
    const int prevX = right - 144;
    const int nextX = right - 44;
    const auto button = [&](int x, std::string_view text, bool enabled, int kind) {
        fillRect(layer, x, top, x + 43, titleBottom, enabled ? slateSteel() : duskSlate());
        drawText(layer, text, x, top + 12, 44, font(FontSize::Small, true),
                 enabled ? textPrimary() : textDisabled(), LV_TEXT_ALIGN_CENTER);
        diagramHits_.push_back({{x, top, x + 43, titleBottom}, kind, 0, 0});
    };
    diagramHits_.push_back({{area.x1, top, area.x2, area.y2}, HitBusTable, 0, 0});
    button(prevX, "<", page != 0u, HitBusPrev);
    button(nextX, ">", page + 1u < pages, HitBusNext);
    Text16 label;
    label.format("%u/%u", static_cast<unsigned>(page + 1u), static_cast<unsigned>(pages));
    drawText(layer, label, prevX + 44, top + 12, 56, font(FontSize::Small),
             textSecondary(), LV_TEXT_ALIGN_CENTER);
    if(model_.busEventCount() == 0u || model_.busSearchActive()) {
        drawText(layer, i18n::tr(model_.busSearchActive() ? "Searching" : "No events", zh), 16,
                 titleBottom + 18, right - 32, font(FontSize::Tiny), textSecondary());
        return;
    }
    const auto first = page * kBusEventPageSize;
    const auto end = std::min(first + kBusEventPageSize, model_.busEventCount());
    const int width = (right - 32) / 2;
    for(std::size_t i = first; i < end; ++i) {
        const auto& event = model_.busEvents()[i];
        const int x = 16 + static_cast<int>((i - first) % 2) * width;
        const int y = titleBottom + 8 + static_cast<int>((i - first) / 2) * 28;
        drawText(layer, format::time(model_.busEventTime(event.startSample)), x, y, 130,
                 font(FontSize::Tiny), textSecondary());
        drawText(layer, busEventLabel(event, model_.busConfig().displayFormat), x + 140, y,
                 width - 148, font(FontSize::Tiny, true), hex(busEventColor(event)));
    }
}

} // namespace freescope
