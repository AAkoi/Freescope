#include "scope_view.hpp"

#include "ui_draw.hpp"
#include "ui_i18n.hpp"

namespace freescope {
using namespace ui;

namespace {

constexpr int kItemH = 54;
constexpr int kSearchH = 40;

Icon iconFor(std::string_view label)
{
    if(label == "Vertical") return Icon::Vertical;
    if(label == "Horizontal") return Icon::Horizontal;
    if(label == "Trigger") return Icon::Trigger;
    if(label == "Acquisition") return Icon::Acquisition;
    if(label == "Measurement") return Icon::Measure;
    if(label == "Cursor") return Icon::Cursor;
    if(label == "Spectrum") return Icon::Spectrum;
    if(label == "Math") return Icon::Math;
    if(label == "Bus") return Icon::Trigger;
    if(label == "Settings") return Icon::Settings;
    return Icon::SaveRecall;
}

} // namespace

void ScopeView::navInput(lv_event_t* event)
{
    auto* view = static_cast<ScopeView*>(lv_event_get_user_data(event));
    view->onNavInput(lv_event_get_code(event), pointerOf(event));
}

void ScopeView::drawNav(lv_layer_t* layer)
{
    navHits_.clear();
    const bool zh = model_.isChinese();
    constexpr auto o = kNavArea;
    fillRect(layer, o.x1, o.y1, o.x2, o.y2, deepSlate());
    fillRect(layer, o.x1, o.y1, o.x1, o.y2, wellSlate());

    fillRect(layer, o.x1 + 14, o.y1 + 12, o.x2 - 14, o.y1 + 12 + kSearchH - 1, hex(0x212A31));
    strokeRect(layer, o.x1 + 14, o.y1 + 12, o.x2 - 14, o.y1 + 12 + kSearchH - 1, seam(), 1);
    drawText(layer, i18n::tr("Search", zh), o.x1 + 26, o.y1 + 18, 110, font(FontSize::Small), textSecondary());
    drawIcon(layer, Icon::Search, o.x2 - 36, o.y1 + 12 + kSearchH / 2, textPrimary(), 0.6);
    navHits_.push_back({{o.x1 + 14, o.y1 + 12, o.x2 - 14, o.y1 + 12 + kSearchH - 1}, 3, -3, 0});

    const auto& items = model_.navItems();
    int y = o.y1 + 12 + kSearchH + 12;
    for(std::size_t i = 0; i < items.size(); ++i) {
        const NavItemState& item = items[i];
        const bool pressed = pressedNav_ == static_cast<int>(i);
        if(item.selected || pressed) {
            fillRect(layer, o.x1 + 1, y, o.x2, y + kItemH - 1, item.selected ? accent() : slateSteel());
        }
        const lv_color_t ink = !item.enabled ? textDisabled() : textPrimary();
        drawIcon(layer, iconFor(item.label), o.x1 + 34, y + kItemH / 2, ink, 0.75);
        drawText(layer, i18n::tr(item.label.view(), zh), o.x1 + 68, y + 14, 140, font(FontSize::Small), ink);
        if(item.enabled) {
            navHits_.push_back({{o.x1, y, o.x2, y + kItemH - 1}, 1, static_cast<int>(i), item.page});
        }
        y += kItemH;
    }

    const int bottom = o.y2 - 84;
    const int half = (o.x2 - o.x1) / 2;
    if(keyboardOpen_) fillRect(layer, o.x1 + 1, bottom + 6, o.x1 + half - 1, bottom + 76, accent());
    const lv_color_t keyboardInk = keyboardOpen_ ? textPrimary() : textSecondary();
    drawIcon(layer, Icon::Keyboard, o.x1 + half / 2, bottom + 28, keyboardInk, 0.7);
    drawText(layer, i18n::tr("Keyboard", zh), o.x1, bottom + 50, half, font(FontSize::Tiny), textPrimary(), LV_TEXT_ALIGN_CENTER);
    navHits_.push_back({{o.x1, bottom + 6, o.x1 + half - 1, bottom + 76}, 2, -2, 0});
    const bool standby = !model_.isRunning();
    if(standby) fillRect(layer, o.x1 + half + 1, bottom + 6, o.x2 - 1, bottom + 76, slateSteel());
    drawIcon(layer, Icon::Power, o.x1 + half + half / 2, bottom + 28, standby ? stopRed() : textSecondary(), 0.7);
    drawText(layer, i18n::tr("Standby", zh), o.x1 + half, bottom + 50, half, font(FontSize::Tiny), textPrimary(), LV_TEXT_ALIGN_CENTER);
    navHits_.push_back({{o.x1 + half, bottom + 6, o.x2, bottom + 76}, 4, -4, 0});
}

void ScopeView::onNavInput(lv_event_code_t code, const lv_point_t& p)
{
    HitRegion* hit = hitAt(navHits_, p);
    if(code == LV_EVENT_PRESSED) {
        pressedNav_ = hit != nullptr ? (hit->kind >= 2 ? hit->a : hit->a) : -1;
    }
    else if(code == LV_EVENT_RELEASED) {
        const int pressed = pressedNav_;
        pressedNav_ = -1;
        if(hit != nullptr && hit->kind == 2 && pressed == -2) {
            toggleKeyboard();
        }
        else if(hit != nullptr && hit->kind == 3 && pressed == -3) {
            openNavSearchKeyboard();
        }
        else if(hit != nullptr && hit->kind == 4 && pressed == -4) {
            const bool wasRunning = model_.isRunning();
            model_.dispatch(UiAction::RunStop);
            model_.showInfoToast(wasRunning ? "Standby: Acquisition paused" : "Acquisition resumed");
            lv_obj_invalidate(diagram_);
        }
        else if(hit != nullptr && hit->kind == 1 && hit->a == pressed && hit->b >= 0) {
            model_.dispatch(UiAction::SelectPage, hit->b);
        }
    }
    else if(code == LV_EVENT_PRESS_LOST) {
        pressedNav_ = -1;
    }
    refresh();
}

} // namespace freescope
