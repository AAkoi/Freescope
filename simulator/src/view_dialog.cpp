#include "scope_view.hpp"

#include <algorithm>

#include "ui_draw.hpp"

namespace freescope {
using namespace ui;

namespace {

enum DialogHit { HitClose = 1, HitChannelTab = 2, HitSection = 3, HitStep = 4, HitTile = 5 };

constexpr int kTabRowH = 62;
constexpr int kTileH = 80;
constexpr int kTileGap = 8;
constexpr int kSectionH = 66;

int tileToken(int tile, int direction)
{
    return tile * 3 + direction + 1;
}

void drawToggle(lv_layer_t* layer, int right, int cy, bool on, bool enabled)
{
    const int x1 = right - 62;
    fillRect(layer, x1, cy - 13, right, cy + 13, on && enabled ? accent() : slateSteel());
    drawText(layer, on ? "On" : "Off", x1, cy - 11, 62, font(FontSize::Tiny),
             enabled ? textPrimary() : textDisabled(), LV_TEXT_ALIGN_CENTER);
}

} // namespace

void ScopeView::dialogInput(lv_event_t* event)
{
    auto* view = static_cast<ScopeView*>(lv_event_get_user_data(event));
    view->onDialogInput(lv_event_get_code(event), pointerOf(event));
}

void ScopeView::drawDialog(lv_layer_t* layer)
{
    dialogHits_.clear();
    constexpr auto o = kDialogArea;
    const auto& d = model_.dialog();
    const lv_color_t well = hex(0x232C32);
    fillRect(layer, o.x1, o.y1, o.x2, o.y2, well);

    /* header */
    fillRect(layer, o.x1, o.y1, o.x2, o.y1 + kDialogHeaderH - 1, duskSlate());
    drawText(layer, d.title, o.x1 + 22, o.y1 + 12, 220, font(FontSize::Body), textPrimary());
    fillRect(layer, o.x1 + 250, o.y1 + 27, o.x2 - 170, o.y1 + 29, hex(0x1E262B));
    fillRect(layer, o.x1 + 250, o.y1 + 15, o.x1 + 264, o.y1 + 41, slateSteel());
    drawIcon(layer, Icon::Help, o.x2 - 110, o.y1 + 28, textPrimary(), 0.7);
    drawIcon(layer, Icon::Close, o.x2 - 34, o.y1 + 28, textPrimary(), 0.9);
    dialogHits_.push_back({{o.x2 - 74, o.y1, o.x2, o.y1 + kDialogHeaderH - 1}, HitClose, 0, 0});

    /* channel tabs */
    int top = o.y1 + kDialogHeaderH;
    if(!d.channelTabs.empty()) {
        fillRect(layer, o.x1, top, o.x2, top + kTabRowH - 1, duskSlate());
        for(std::size_t i = 0; i < d.channelTabs.size(); ++i) {
            const int x = o.x1 + 14 + static_cast<int>(i) * 100;
            const bool on = static_cast<int>(i) == d.activeChannelTab;
            fillRect(layer, x, top + 4, x + 96, top + kTabRowH - 1, on ? slateSteel() : hex(0x232C32));
            fillRect(layer, x, top + 4, x + 96, top + 9, channelColor(i));
            drawText(layer, d.channelTabs[i], x, top + 22, 96, font(FontSize::Body, true),
                     textPrimary(), LV_TEXT_ALIGN_CENTER);
            if(i < d.channelTabEnabled.size() && d.channelTabEnabled[i]) {
                fillRect(layer, x + 78, top + 42, x + 90, top + 54, runGreen());
            }
            dialogHits_.push_back({{x, top + 4, x + 96, top + kTabRowH - 1}, HitChannelTab,
                                   static_cast<int>(i), 0});
        }
        top += kTabRowH;
    }
    fillRect(layer, o.x1, top, o.x2, top + 2, accent());
    top += 3;

    /* section rail (omitted for pages without sections) */
    const int railW = d.sections.empty() ? 0 : kSectionRailW;
    if(railW > 0) {
        fillRect(layer, o.x1, top, o.x1 + railW - 1, o.y2, hex(0x181F23));
    }
    for(std::size_t i = 0; i < d.sections.size(); ++i) {
        const int y = top + static_cast<int>(i) * kSectionH;
        const bool on = static_cast<int>(i) == d.activeSection;
        if(on) {
            fillRect(layer, o.x1, y, o.x1 + kSectionRailW - 1, y + kSectionH - 2, duskSlate());
            fillRect(layer, o.x1, y, o.x1 + 4, y + kSectionH - 2, accent());
        }
        drawText(layer, d.sections[i], o.x1 + 20, y + 20, kSectionRailW - 24, font(FontSize::Small),
                 on ? textPrimary() : textSecondary());
        dialogHits_.push_back({{o.x1, y, o.x1 + kSectionRailW - 1, y + kSectionH - 2}, HitSection,
                               static_cast<int>(i), 0});
    }

    /* tiles */
    const int gridX = o.x1 + railW + 18;
    const int gridW = o.x2 - 18 - gridX + 1;
    const int colW = (gridW - 14) / 2;
    for(std::size_t i = 0; i < d.tiles.size(); ++i) {
        const DialogTile& t = d.tiles[i];
        const int x = gridX + t.column * (colW + 14);
        const int w = t.columnSpan >= 2 ? gridW : colW;
        const int y = top + 12 + t.row * (kTileH + kTileGap);
        const int idx = static_cast<int>(i);
        const bool pressed = pressedTile_ == tileToken(idx, 0);
        const lv_color_t ink = t.enabled ? textPrimary() : textDisabled();
        fillRect(layer, x, y, x + w - 1, y + kTileH - 1, pressed ? slateSteel() : duskSlate());
        if(t.kind != TileKind::Action) {
            fillRect(layer, x, y + 30, x + w - 1, y + kTileH - 1, hex(0x181F23));
        }
        if(t.kind != TileKind::Action) {
            drawText(layer, t.title, x + 12, y + 5, w - 24, font(FontSize::Tiny), textSecondary());
        }
        const int cy = y + 55;
        if(t.enabled) {
            dialogHits_.push_back({{x, y, x + w - 1, y + kTileH - 1}, HitTile, idx, 0});
        }
        switch(t.kind) {
            case TileKind::Toggle:
                drawToggle(layer, x + w - 14, cy, t.on, t.enabled);
                break;
            case TileKind::Value:
                drawText(layer, t.value, x + 90, cy - 14, w - 104, font(FontSize::Body, true), ink,
                         LV_TEXT_ALIGN_RIGHT);
                for(int s = 0; s < 2 && t.enabled; ++s) {
                    const int sx = x + 6 + s * 40;
                    const bool sp = pressedTile_ == tileToken(idx, s == 0 ? -1 : 1);
                    fillRect(layer, sx, y + 34, sx + 34, y + kTileH - 5, sp ? accent() : slateSteel());
                    drawLine(layer, sx + 10, cy, sx + 24, cy, textPrimary(), 2);
                    if(s == 1) {
                        drawLine(layer, sx + 17, cy - 7, sx + 17, cy + 7, textPrimary(), 2);
                    }
                    dialogHits_.push_back({{sx, y + 34, sx + 34, y + kTileH - 5}, HitStep, idx,
                                           s == 0 ? -1 : 1});
                }
                break;
            case TileKind::Dropdown:
                fillRect(layer, x + w - 44, y + 30, x + w - 1, y + kTileH - 1, slateSteel());
                drawIcon(layer, Icon::Chevron, x + w - 22, cy, ink, 0.8);
                drawText(layer, t.value, x + 12, cy - 14, w - 66, font(FontSize::Body, true), ink,
                         LV_TEXT_ALIGN_RIGHT);
                break;
            case TileKind::Text:
                drawText(layer, t.value, x + 12, cy - 14, w - 24, font(FontSize::Body), ink);
                break;
            case TileKind::Action:
                fillRect(layer, x, y, x + w - 1, y + kTileH - 1, pressed ? accent() : slateSteel());
                drawText(layer, t.value.empty() ? std::string_view(t.title) : std::string_view(t.value),
                         x, y + kTileH / 2 - 14, w,
                         font(FontSize::Body, true), ink, LV_TEXT_ALIGN_CENTER);
                break;
        }
    }
}

void ScopeView::onDialogInput(lv_event_code_t code, const lv_point_t& p)
{
    HitRegion* hit = hitAt(dialogHits_, p);
    if(code == LV_EVENT_PRESSED) {
        pressedTile_ = (hit != nullptr && (hit->kind == HitTile || hit->kind == HitStep))
                           ? tileToken(hit->a, hit->kind == HitStep ? hit->b : 0) : -1;
        if(hit != nullptr && hit->kind == HitStep) {
            model_.dispatch(UiAction::TileActivate, hit->a, hit->b);
        }
    }
    else if(code == LV_EVENT_RELEASED && hit != nullptr) {
        const int pressed = pressedTile_;
        pressedTile_ = -1;
        switch(hit->kind) {
            case HitClose: model_.dispatch(UiAction::CloseMenu); break;
            case HitChannelTab: model_.dispatch(UiAction::SelectChannel, hit->a); break;
            case HitSection: model_.dispatch(UiAction::SelectSection, hit->a); break;
            case HitTile:
                if(pressed == tileToken(hit->a, 0)) {
                    model_.dispatch(UiAction::TileActivate, hit->a, 0);
                }
                break;
            default: break;
        }
    }
    else if(code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        pressedTile_ = -1;
    }
    refresh();
}

} // namespace freescope
