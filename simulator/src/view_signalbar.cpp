#include "scope_view.hpp"

#include <algorithm>
#include <cmath>

#include "ui_draw.hpp"
#include "ui_i18n.hpp"

namespace freescope {
using namespace ui;

namespace {

enum SignalHit { HitCard = 1, HitChannel = 2, HitActivator = 3, HitMenu = 4, HitCardClose = 5 };

void drawActivator(lv_layer_t* layer, int x, lv_color_t strip, std::string_view top, std::string_view name,
                   bool enabled)
{
    fillRect(layer, x, kSignalBarY, x + kActivatorW - 2, kScreenH - 1, duskSlate());
    fillRect(layer, x, kSignalBarY, x + kActivatorW - 2, kSignalBarY + 5, strip);
    const lv_color_t ink = enabled ? textPrimary() : textDisabled();
    if(!top.empty()) {
        drawText(layer, top, x, kSignalBarY + 20, kActivatorW - 1, font(FontSize::Small), ink,
                 LV_TEXT_ALIGN_CENTER);
    }
    drawText(layer, name, x, kSignalBarY + (!top.empty() ? 46 : 34), kActivatorW - 1,
             font(FontSize::Small), ink, LV_TEXT_ALIGN_CENTER);
}

} // namespace

void ScopeView::signalInput(lv_event_t* event)
{
    auto* view = static_cast<ScopeView*>(lv_event_get_user_data(event));
    view->onSignalInput(lv_event_get_code(event), pointerOf(event));
}

void ScopeView::drawSignalBar(lv_layer_t* layer)
{
    signalHits_.clear();
    fillRect(layer, 0, kSignalBarY, kScreenW - 1, kScreenH - 1, deepSlate());
    const auto& cards = model_.signalCards();
    int x = 0;
    for(std::size_t i = 0; i < cards.size(); ++i) {
        const SignalCardState& card = cards[i];
        if(!card.enabled) {
            continue;
        }
        const lv_color_t color = i == kChannelCount ? mathTeal() : channelColor(i);
        fillRect(layer, x, kSignalBarY, x + kCardW - 2, kScreenH - 1, deepSlate());
        fillRect(layer, x, kSignalBarY, x + kCardW - 2, kSignalBarY + kCardHeaderH - 1, color);
        if(i < kChannelCount && !model_.channels()[i].label.empty()) {
            FixedString<80> hdrName(card.name.view());
            hdrName.append(" \u00B7 ");
            hdrName.append(model_.channels()[i].label.view());
            drawText(layer, hdrName, x + 10, kSignalBarY + 2, kCardW - 48, font(FontSize::Small, true), hex(0x000000));
        }
        else {
            drawText(layer, card.name, x + 10, kSignalBarY + 2, 60, font(FontSize::Small, true), hex(0x000000));
        }
        drawLine(layer, x + kCardW - 30, kSignalBarY + 13, x + kCardW - 14, kSignalBarY + 13, hex(0x000000), 2);
        drawText(layer, card.scale, x + 10, kSignalBarY + 30, 150, font(FontSize::Value, true), textPrimary());
        drawText(layer, i18n::tr(card.bandwidth.view(), model_.isChinese()), x + 150, kSignalBarY + 34, 130,
                 font(FontSize::Tiny), textPrimary(), LV_TEXT_ALIGN_RIGHT);
        drawText(layer, card.coupling, x + 150, kSignalBarY + 54, 130, font(FontSize::Tiny), textPrimary(),
                 LV_TEXT_ALIGN_RIGHT);
        drawText(layer, card.offset, x + 10, kSignalBarY + 72, 120, font(FontSize::Tiny), textSecondary());
        if(card.selected) {
            strokeRect(layer, x, kSignalBarY, x + kCardW - 2, kScreenH - 1, color, 2);
        }
        signalHits_.push_back({{x, kSignalBarY, x + kCardW - 2, kScreenH - 1}, HitCard, static_cast<int>(i), 0});
        signalHits_.push_back({{x + kCardW - 46, kSignalBarY, x + kCardW - 2, kSignalBarY + 43},
                               HitCardClose, static_cast<int>(i), 0});
        x += kCardW;
    }

    std::array<std::size_t, kChannelCount> inactive{};
    std::size_t inactiveCount = 0;
    for(std::size_t i = 0; i < cards.size(); ++i) {
        if(!cards[i].enabled) {
            inactive[inactiveCount++] = i;
        }
    }
    const int menuX = kScreenW - kMenuButtonW;
    int ax = menuX - static_cast<int>(inactiveCount + 3) * kActivatorW - 2;
    for(std::size_t i = 0; i < inactiveCount; ++i) {
        const auto ch = inactive[i];
        drawActivator(layer, ax, channelColor(ch), "", cards[ch].name, true);
        signalHits_.push_back({{ax, kSignalBarY, ax + kActivatorW - 2, kScreenH - 1}, HitChannel,
                               static_cast<int>(ch), 0});
        ax += kActivatorW;
    }
    /* Activator strip: state and labels come from the model so a lit Math or
       Spec key reflects the instrument, and every key is clickable. */
    const bool zh = model_.isChinese();
    const auto& activators = model_.activators();
    static const lv_color_t strips[3] = {mathTeal(), refViolet(), specPink()};
    for(std::size_t i = 0; i < activators.size() && i < 3; ++i) {
        const auto actLabel = i18n::trDynamic(activators[i].label.view(), zh);
        drawActivator(layer, ax, strips[i], activators[i].plus ? "+" : "", actLabel.view(),
                      activators[i].active);
        signalHits_.push_back({{ax, kSignalBarY, ax + kActivatorW - 2, kScreenH - 1}, HitActivator,
                               static_cast<int>(i), 0});
        ax += kActivatorW;
    }

    const bool open = model_.menuOpen();
    const bool pressed = pressedSignal_ == HitMenu * 100;
    fillRect(layer, menuX, kSignalBarY, kScreenW - 1, kScreenH - 1,
             open ? accent() : (pressed ? pressedBlue() : slateSteel()));
    drawIcon(layer, Icon::Menu, menuX + kMenuButtonW / 2, kSignalBarY + 34, textPrimary(), 0.9);
    drawText(layer, i18n::tr("Menu", zh), menuX, kSignalBarY + 60, kMenuButtonW, font(FontSize::Small), textPrimary(),
             LV_TEXT_ALIGN_CENTER);
    signalHits_.push_back({{menuX, kSignalBarY, kScreenW - 1, kScreenH - 1}, HitMenu, 0, 0});
}

void ScopeView::onSignalInput(lv_event_code_t code, const lv_point_t& p)
{
    HitRegion* hit = hitAt(signalHits_, p);
    if(code == LV_EVENT_PRESSED) {
        pressedSignal_ = hit != nullptr ? hit->kind * 100 + hit->a : -1;
        dragStart_ = dragNow_ = p;
        dragMoved_ = false;
        dropPane_ = -1;
        drag_ = (hit != nullptr && hit->kind == HitCard) ? DragChannelCard : DragNone;
        dragChannel_ = hit != nullptr ? hit->a : -1;
        refresh();
        return;
    }
    if(code == LV_EVENT_PRESSING && drag_ == DragChannelCard) {
        dragNow_ = p;
        if(!dragMoved_ && std::hypot(p.x - dragStart_.x, p.y - dragStart_.y) > 18) {
            dragMoved_ = true;
        }
        if(dragMoved_) {
            const DiagramGeometry g = computeGeometry();
            dropPane_ = paneAt(g, p);
            if(dropPane_ >= 0) {
                const lv_area_t& a = g.areas[static_cast<std::size_t>(dropPane_)];
                const double fx = static_cast<double>(p.x - a.x1) /
                                  std::max(1, static_cast<int>(a.x2 - a.x1));
                const double fy = static_cast<double>(p.y - a.y1) /
                                  std::max(1, static_cast<int>(a.y2 - a.y1));
                const double edge = std::min({fx, 1.0 - fx, fy, 1.0 - fy});
                dropZone_ = DropZone::Overlay;
                if(edge < 0.28) {
                    if(edge == fx) dropZone_ = DropZone::Left;
                    else if(edge == 1.0 - fx) dropZone_ = DropZone::Right;
                    else if(edge == fy) dropZone_ = DropZone::Above;
                    else dropZone_ = DropZone::Below;
                }
            }
        }
        refresh();
        return;
    }
    if(code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        const int token = pressedSignal_;
        pressedSignal_ = -1;
        const bool wasDrag = drag_ == DragChannelCard;
        drag_ = DragNone;
        if(code == LV_EVENT_RELEASED && wasDrag && dragMoved_) {
            finishChannelDrag(p);
        }
        else if(code == LV_EVENT_RELEASED && hit != nullptr && hit->kind * 100 + hit->a == token) {
            if(hit->kind == HitCardClose) {
                if(hit->a == static_cast<int>(kChannelCount)) {
                    model_.configureMath(false, model_.mathOperation(), model_.mathSourceA(), model_.mathSourceB());
                }
                else {
                    model_.dispatch(UiAction::ToggleChannel, hit->a);
                }
            }
            else if(hit->kind == HitCard) {
                if(hit->a >= static_cast<int>(kChannelCount)) {
                    model_.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Math));
                }
                else {
                    const bool alreadySelected = static_cast<std::size_t>(hit->a) == model_.selectedChannelIndex();
                    model_.dispatch(UiAction::SelectChannel, hit->a);
                    if(alreadySelected || (model_.menuOpen() && model_.page() == MenuPage::Vertical)) {
                        model_.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Vertical));
                    }
                }
            }
            else if(hit->kind == HitChannel) {
                model_.dispatch(UiAction::ToggleChannel, hit->a);
                model_.dispatch(UiAction::SelectChannel, hit->a);
            }
            else if(hit->kind == HitActivator) {
                /* Math enables M1 if off & opens Math; Ref toggles/captures; Spec toggles spectrum. */
                if(hit->a == 2) {
                    model_.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::AddSpectrum));
                }
                else if(hit->a == 1) {
                    model_.toggleRefWaveform();
                }
                else {
                    if(!model_.mathEnabled()) {
                        model_.configureMath(true, model_.mathOperation(), model_.mathSourceA(), model_.mathSourceB());
                    }
                    model_.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Math));
                }
            }
            else {
                model_.dispatch(UiAction::ToggleMenu);
            }
        }
        dragMoved_ = false;
        dropPane_ = -1;
        refresh();
    }
}

void ScopeView::finishChannelDrag(const lv_point_t&)
{
    if(dropPane_ >= 0 && dragChannel_ >= 0) {
        model_.dropChannel(static_cast<std::size_t>(dragChannel_),
                           static_cast<std::size_t>(dropPane_), dropZone_);
    }
}

} // namespace freescope
