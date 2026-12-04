#include "scope_view.hpp"

#include <algorithm>

#include "ui_draw.hpp"
#include "ui_i18n.hpp"

namespace freescope {
using namespace ui;

namespace {

enum DialogHit { HitClose = 1, HitChannelTab = 2, HitSection = 3, HitStep = 4,
                 HitTile = 5, HitSlider = 6, HitSlotSave = 7, HitSlotRecall = 8,
                 HitDropdownOption = 9, HitTileDelete = 10,
                 HitOpacitySlider = 11, HitHelp = 12 };

const char* helpTextForPage(MenuPage page)
{
    switch(page) {
        case MenuPage::Vertical: return "Vertical: Tap value for keypad, or drag trace vertically";
        case MenuPage::Horizontal: return "Horizontal: Tap Time/div for keypad, or press Left/Right";
        case MenuPage::Trigger: return "Trigger: Drag right-edge T badge directly on screen";
        case MenuPage::Acquisition: return "Acquisition: Choose Sample/Peak/HighRes/Average mode";
        case MenuPage::Measurement: return "Measurement: Add up to 8 metrics; view Stats tab below";
        case MenuPage::Cursor: return "Cursor: Drag X1/X2 and Y1/Y2 lines directly on grid";
        case MenuPage::Spectrum: return "Spectrum: 1024-pt FFT in dBV; adjust Span & Window";
        case MenuPage::Math: return "Math: Configure M1 Add/Sub/Mul/Inv/FFT from C1-C4";
        case MenuPage::Bus: return "Bus: Choose decoder and sources, or enable the demo signal";
        case MenuPage::Settings: return "Settings: Adjust intensity, persistence, and trace style";
        case MenuPage::SaveRecall: return "Save/Recall: Store up to 3 complete instrument setups";
    }
    return "Freescope MXO5 Help";
}

constexpr int kTabRowH = 62;
constexpr int kTileH = 80;
constexpr int kTileGap = 8;
constexpr int kSectionH = 66;

struct SliderTrack {
    int left;
    int right;
    int centerY;
};

SliderTrack sliderTrack(int x, int y, int width)
{
    return {x + 18, x + width - 94, y + 57};
}

int tileToken(int tile, int direction)
{
    return tile * 3 + direction + 1;
}

void drawToggle(lv_layer_t* layer, int right, int cy, bool on, bool enabled, bool zh)
{
    const int x1 = right - 62;
    fillRect(layer, x1, cy - 13, right, cy + 13, on && enabled ? accent() : slateSteel());
    drawText(layer, i18n::tr(on ? "On" : "Off", zh), x1, cy - 11, 62, font(FontSize::Tiny),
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
    const bool zh = model_.isChinese();
    constexpr auto o = kDialogArea;
    const auto& d = model_.dialog();
    const lv_color_t well = wellSlate();
    fillRect(layer, o.x1, o.y1, o.x2, o.y2, well, dialogOpacity_);

    /* header */
    fillRect(layer, o.x1, o.y1, o.x2, o.y1 + kDialogHeaderH - 1, duskSlate(), dialogOpacity_);
    drawText(layer, i18n::tr(d.title.view(), zh), o.x1 + 22, o.y1 + 12, 220, font(FontSize::Body), textPrimary());
    /* Header dialog opacity slider (UI-012: live 65%-100% transparency control + % readout). */
    const int opLeft = o.x1 + 250;
    const int opRight = o.x2 - 216;
    const int opSpan = std::max(1, opRight - opLeft - 14);
    const int opNorm = std::clamp<int>(dialogOpacity_, 165, 255) - 165;
    const int opThumbX = opLeft + (opNorm * opSpan) / 90;
    fillRect(layer, opLeft, o.y1 + 27, opRight, o.y1 + 29, hex(0x1E262B));
    fillRect(layer, opLeft, o.y1 + 27, opThumbX + 7, o.y1 + 29, accent());
    fillRect(layer, opThumbX, o.y1 + 15, opThumbX + 14, o.y1 + 41, slateSteel());
    strokeRect(layer, opThumbX, o.y1 + 15, opThumbX + 14, o.y1 + 41, accent(), 1);
    FixedString<12> opPct;
    opPct.format("%d%%", (std::clamp<int>(dialogOpacity_, 165, 255) * 100 + 127) / 255);
    drawText(layer, opPct, opRight + 8, o.y1 + 18, 46, font(FontSize::Tiny), textSecondary());
    drawIcon(layer, Icon::Help, o.x2 - 110, o.y1 + 28, textPrimary(), 0.7);
    drawIcon(layer, Icon::Close, o.x2 - 34, o.y1 + 28, textPrimary(), 0.9);
    dialogHits_.push_back({{opLeft - 6, o.y1 + 8, opRight + 6, o.y1 + kDialogHeaderH - 8}, HitOpacitySlider, 0, 0});
    dialogHits_.push_back({{o.x2 - 138, o.y1, o.x2 - 78, o.y1 + kDialogHeaderH - 1}, HitHelp, 0, 0});
    dialogHits_.push_back({{o.x2 - 74, o.y1, o.x2, o.y1 + kDialogHeaderH - 1}, HitClose, 0, 0});

    /* channel tabs */
    int top = o.y1 + kDialogHeaderH;
    if(!d.channelTabs.empty()) {
        fillRect(layer, o.x1, top, o.x2, top + kTabRowH - 1, duskSlate(), dialogOpacity_);
        for(std::size_t i = 0; i < d.channelTabs.size(); ++i) {
            const int x = o.x1 + 14 + static_cast<int>(i) * 100;
            const bool on = static_cast<int>(i) == d.activeChannelTab;
            fillRect(layer, x, top + 4, x + 96, top + kTabRowH - 1, on ? slateSteel() : wellSlate(), dialogOpacity_);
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
        fillRect(layer, o.x1, top, o.x1 + railW - 1, o.y2, inkSlate(), dialogOpacity_);
    }
    for(std::size_t i = 0; i < d.sections.size(); ++i) {
        const int y = top + static_cast<int>(i) * kSectionH;
        const bool on = static_cast<int>(i) == d.activeSection;
        if(on) {
            fillRect(layer, o.x1, y, o.x1 + kSectionRailW - 1, y + kSectionH - 2, duskSlate(), dialogOpacity_);
            fillRect(layer, o.x1, y, o.x1 + 4, y + kSectionH - 2, accent());
        }
        drawText(layer, i18n::tr(d.sections[i].view(), zh), o.x1 + 20, y + 20, kSectionRailW - 24, font(FontSize::Small),
                 on ? textPrimary() : textSecondary());
        dialogHits_.push_back({{o.x1, y, o.x1 + kSectionRailW - 1, y + kSectionH - 2}, HitSection,
                               static_cast<int>(i), 0});
    }

    /* tiles */
    const int gridX = o.x1 + railW + 18;
    const int gridW = o.x2 - 18 - gridX + 1;
    const int colW = (gridW - 14) / 2;
    if(openDropdownTile_ >= 0 &&
       (dropdownPage_ != model_.page() || dropdownSection_ != d.activeSection ||
        static_cast<std::size_t>(openDropdownTile_) >= d.tiles.size() ||
        d.tiles[static_cast<std::size_t>(openDropdownTile_)].kind != TileKind::Dropdown ||
        !d.tiles[static_cast<std::size_t>(openDropdownTile_)].enabled)) {
        openDropdownTile_ = -1;
    }
    int dropdownTileX = 0;
    int dropdownTileY = 0;
    int dropdownTileW = 0;
    for(std::size_t i = 0; i < d.tiles.size(); ++i) {
        const DialogTile& t = d.tiles[i];
        const int x = gridX + t.column * (colW + 14);
        const int w = t.columnSpan >= 2 ? gridW : colW;
        const int y = top + 12 + t.row * (kTileH + kTileGap);
        const int idx = static_cast<int>(i);
        const bool pressed = pressedTile_ == tileToken(idx, 0);
        const bool isOpenDropdown = idx == openDropdownTile_;
        const bool isActiveTarget = t.enabled && idx == model_.activeTile() &&
                                    t.kind != TileKind::Action && t.kind != TileKind::MeasurementItem;
        const lv_color_t ink = t.enabled ? textPrimary() : textDisabled();
        fillRect(layer, x, y, x + w - 1, y + kTileH - 1, pressed ? slateSteel() : duskSlate(), dialogOpacity_);
        if(t.kind != TileKind::Action) {
            fillRect(layer, x, y + 30, x + w - 1, y + kTileH - 1, inkSlate(), dialogOpacity_);
        }
        if(isActiveTarget) {
            fillRect(layer, x, y, x + 3, y + kTileH - 1, accent());
        }
        if(t.kind != TileKind::Action) {
            const auto tileTitle = i18n::trDynamic(t.title.view(), zh);
            drawText(layer, tileTitle, x + 12, y + 5, w - 24, font(FontSize::Tiny), textSecondary());
        }
        const int cy = y + 55;
        if(t.enabled && t.kind != TileKind::Slot && t.kind != TileKind::MeasurementItem) {
            dialogHits_.push_back({{x, y, x + w - 1, y + kTileH - 1}, HitTile, idx, 0});
        }
        switch(t.kind) {
            case TileKind::Toggle:
                drawToggle(layer, x + w - 14, cy, t.on, t.enabled, zh);
                break;
            case TileKind::Value:
                drawText(layer, t.value, x + 98, cy - 14, w - 110, font(FontSize::Body, true), ink,
                         LV_TEXT_ALIGN_RIGHT);
                for(int s = 0; s < 2 && t.enabled; ++s) {
                    const int sx = x + 4 + s * 46;
                    const bool sp = pressedTile_ == tileToken(idx, s == 0 ? -1 : 1);
                    fillRect(layer, sx, y + 32, sx + 43, y + 75, sp ? accent() : slateSteel());
                    drawLine(layer, sx + 15, cy, sx + 29, cy, textPrimary(), 2);
                    if(s == 1) {
                        drawLine(layer, sx + 22, cy - 7, sx + 22, cy + 7, textPrimary(), 2);
                    }
                    dialogHits_.push_back({{sx, y + 32, sx + 43, y + 75}, HitStep, idx,
                                           s == 0 ? -1 : 1});
                }
                break;
            case TileKind::Slider: {
                const SliderTrack track = sliderTrack(x, y, w);
                const int percentage = std::clamp(t.valuePercent, 0, 100);
                const int thumbX = track.left + (track.right - track.left) * percentage / 100;
                drawLine(layer, track.left, track.centerY, track.right, track.centerY, slateSteel(), 5);
                drawLine(layer, track.left, track.centerY, thumbX, track.centerY, accent(), 5);
                fillRect(layer, thumbX - 6, track.centerY - 10, thumbX + 6, track.centerY + 10, accent());
                drawText(layer, t.value, x + w - 88, cy - 14, 76, font(FontSize::Body, true), ink,
                         LV_TEXT_ALIGN_RIGHT);
                if(t.enabled) {
                    dialogHits_.push_back({{track.left - 10, y + 34, track.right + 10, y + kTileH - 5},
                                           HitSlider, idx, 0});
                }
                break;
            }
            case TileKind::Dropdown: {
                fillRect(layer, x + w - 44, y + 30, x + w - 1, y + kTileH - 1,
                         isOpenDropdown ? accent() : slateSteel());
                if(isOpenDropdown) {
                    strokeRect(layer, x, y, x + w - 1, y + kTileH - 1, accent(), 2);
                    dropdownTileX = x;
                    dropdownTileY = y;
                    dropdownTileW = w;
                }
                drawIcon(layer, Icon::Chevron, x + w - 22, cy, ink, 0.8);
                const auto dropVal = i18n::trDynamic(t.value.view(), zh);
                drawText(layer, dropVal, x + 12, cy - 14, w - 66, font(FontSize::Body, true), ink,
                         LV_TEXT_ALIGN_RIGHT);
                break;
            }
            case TileKind::Text: {
                if(t.value.empty() && t.enabled) {
                    drawText(layer, i18n::tr("Tap to add label...", zh), x + 12, cy - 14, w - 24,
                             font(FontSize::Small), textSecondary());
                    strokeRect(layer, x + 2, y + 31, x + w - 3, y + kTileH - 2, slateSteel(), 1);
                }
                else {
                    const auto txtVal = i18n::trDynamic(t.value.view(), zh);
                    drawText(layer, txtVal, x + 12, cy - 14, w - 24, font(FontSize::Body), ink);
                }
                break;
            }
            case TileKind::Action: {
                fillRect(layer, x, y, x + w - 1, y + kTileH - 1,
                         !t.enabled ? deepSlate() : (pressed ? accent() : slateSteel()));
                const auto actTxt = i18n::trDynamic(t.value.empty() ? std::string_view(t.title) : std::string_view(t.value), zh);
                drawText(layer, actTxt, x, y + kTileH / 2 - 14, w,
                         font(FontSize::Body, true), ink, LV_TEXT_ALIGN_CENTER);
                break;
            }
            case TileKind::MeasurementItem: {
                constexpr int delW = 46;
                const int delX = x + w - delW;
                const bool delPressed = pressedTile_ == tileToken(idx, -1);
                drawText(layer, t.value, x + 12, cy - 14, w - delW - 22, font(FontSize::Body, true),
                         t.value == "---" ? textDisabled() : textPrimary());
                fillRect(layer, delX, y + 30, x + w - 1, y + kTileH - 1,
                         delPressed ? stopRed() : slateSteel());
                drawIcon(layer, Icon::Close, delX + delW / 2, cy, textPrimary(), 0.65);
                dialogHits_.push_back({{delX, y + 30, x + w - 1, y + kTileH - 1}, HitTileDelete, idx, -1});
                break;
            }
            case TileKind::Slot: {
                const int buttonY = y + 32;
                const int saveX = x + w - 214;
                const int recallX = x + w - 108;
                const auto slotVal = i18n::trDynamic(t.value.view(), zh);
                drawText(layer, slotVal, x + 12, y + 43, w - 238, font(FontSize::Small),
                         t.on ? textPrimary() : textSecondary());
                fillRect(layer, saveX, buttonY, saveX + 95, buttonY + 43,
                         pressedTile_ == tileToken(idx, -1) ? accent() : slateSteel());
                fillRect(layer, recallX, buttonY, recallX + 95, buttonY + 43,
                         pressedTile_ == tileToken(idx, 1) ? accent() : (t.on ? slateSteel() : deepSlate()));
                drawText(layer, i18n::tr("Save", zh), saveX, buttonY + 12, 96, font(FontSize::Small),
                         textPrimary(), LV_TEXT_ALIGN_CENTER);
                drawText(layer, i18n::tr("Recall", zh), recallX, buttonY + 12, 96, font(FontSize::Small),
                         t.on ? textPrimary() : textDisabled(), LV_TEXT_ALIGN_CENTER);
                dialogHits_.push_back({{saveX, buttonY, saveX + 95, buttonY + 43}, HitSlotSave, idx, -1});
                dialogHits_.push_back({{recallX, buttonY, recallX + 95, buttonY + 43}, HitSlotRecall, idx, 1});
                break;
            }
        }
    }

    /* Floating dropdown overlay (rendered last so it sits above all tiles). */
    if(openDropdownTile_ >= 0) {
        const DropdownOptionList opts = model_.dropdownOptions(openDropdownTile_);
        if(opts.count > 0) {
            constexpr int kOptH = 46;
            const int cols = opts.count > 6 ? 2 : 1;
            const int rows = static_cast<int>((opts.count + static_cast<std::size_t>(cols) - 1U) /
                                              static_cast<std::size_t>(cols));
            const int popW = cols > 1 ? gridW : dropdownTileW;
            const int popX = cols > 1 ? gridX : dropdownTileX;
            const int popH = rows * kOptH + 4;
            int popY = dropdownTileY + kTileH + 2;
            if(popY + popH > o.y2 - 8) {
                popY = std::max(top + 4, dropdownTileY - popH - 2);
            }
            const int itemW = (popW - 4) / cols;
            fillRect(layer, popX, popY, popX + popW - 1, popY + popH - 1, wellSlate());
            strokeRect(layer, popX, popY, popX + popW - 1, popY + popH - 1, accent(), 2);
            for(std::size_t k = 0; k < opts.count; ++k) {
                const int col = static_cast<int>(k) % cols;
                const int row = static_cast<int>(k) / cols;
                const int ix = popX + 2 + col * itemW;
                const int iy = popY + 2 + row * kOptH;
                const int iw = (col == cols - 1) ? (popX + popW - 2 - ix) : itemW;
                const bool selected = static_cast<int>(k) == opts.selected;
                fillRect(layer, ix, iy, ix + iw - 1, iy + kOptH - 2,
                         selected ? accent() : inkSlate());
                const auto optLbl = i18n::trDynamic(opts.labels[k], zh);
                drawText(layer, optLbl, ix + 14, iy + 9, iw - 28,
                         font(FontSize::Small, selected), textPrimary());
                dialogHits_.push_back({{ix, iy, ix + iw - 1, iy + kOptH - 2},
                                       HitDropdownOption, static_cast<int>(k), openDropdownTile_});
            }
        }
    }
}

void ScopeView::onDialogInput(lv_event_code_t code, const lv_point_t& p)
{
    HitRegion* hit = hitAt(dialogHits_, p);
    if(code == LV_EVENT_PRESSED) {
        if(openDropdownTile_ >= 0) {
            if(hit != nullptr && hit->kind == HitDropdownOption) {
                pressedTile_ = -1;
            }
            else {
                pressedTile_ = -1;
            }
            return;
        }
        pressedTile_ = (hit != nullptr && (hit->kind == HitTile || hit->kind == HitStep ||
                                            hit->kind == HitSlotSave || hit->kind == HitSlotRecall ||
                                            hit->kind == HitTileDelete))
                           ? tileToken(hit->a, (hit->kind == HitStep || hit->kind == HitTileDelete) ? hit->b : 0) : -1;
        if(hit != nullptr && (hit->kind == HitSlotSave || hit->kind == HitSlotRecall)) {
            pressedTile_ = tileToken(hit->a, hit->b);
        }
        if(hit != nullptr && hit->kind == HitOpacitySlider) {
            dialogOpacityDrag_ = true;
            const int opLeft = kDialogArea.x1 + 250;
            const int opRight = kDialogArea.x2 - 216;
            const int clamped = std::clamp<int>(p.x, opLeft, opRight);
            dialogOpacity_ = static_cast<lv_opa_t>(165 + ((clamped - opLeft) * 90) / std::max(1, opRight - opLeft));
            lv_obj_invalidate(dialog_);
        }
        if(hit != nullptr && hit->kind == HitSlider) {
            sliderDrag_ = hit->a;
            model_.dispatch(UiAction::TileActivate, hit->a, 0);
            updateDialogSlider(sliderDrag_, p.x);
        }
        if(hit != nullptr && hit->kind == HitStep) {
            model_.dispatch(UiAction::TileActivate, hit->a, hit->b);
        }
    }
    else if(code == LV_EVENT_PRESSING && dialogOpacityDrag_) {
        const int opLeft = kDialogArea.x1 + 250;
        const int opRight = kDialogArea.x2 - 216;
        const int clamped = std::clamp<int>(p.x, opLeft, opRight);
        dialogOpacity_ = static_cast<lv_opa_t>(165 + ((clamped - opLeft) * 90) / std::max(1, opRight - opLeft));
        lv_obj_invalidate(dialog_);
    }
    else if(code == LV_EVENT_PRESSING && sliderDrag_ >= 0) {
        updateDialogSlider(sliderDrag_, p.x);
    }
    else if(code == LV_EVENT_RELEASED && openDropdownTile_ >= 0) {
        if(hit != nullptr && hit->kind == HitDropdownOption) {
            model_.selectDropdownOption(hit->b, hit->a);
            openDropdownTile_ = -1;
        }
        else if(hit != nullptr && hit->kind == HitTile && hit->a == openDropdownTile_) {
            openDropdownTile_ = -1;
        }
        else if(hit != nullptr && hit->kind == HitTile &&
                hit->a >= 0 && static_cast<std::size_t>(hit->a) < model_.dialog().tiles.size() &&
                model_.dialog().tiles[static_cast<std::size_t>(hit->a)].kind == TileKind::Dropdown) {
            openDropdownTile_ = hit->a;
            dropdownPage_ = model_.page();
            dropdownSection_ = model_.dialog().activeSection;
        }
        else if(hit != nullptr && hit->kind == HitClose) {
            openDropdownTile_ = -1;
            model_.dispatch(UiAction::CloseMenu);
        }
        else {
            openDropdownTile_ = -1;
        }
        pressedTile_ = -1;
        lv_obj_invalidate(dialog_);
        refresh();
        return;
    }
    else if(code == LV_EVENT_RELEASED && hit != nullptr) {
        if(dialogOpacityDrag_) {
            dialogOpacityDrag_ = false;
        }
        if(sliderDrag_ >= 0) {
            updateDialogSlider(sliderDrag_, p.x);
            sliderDrag_ = -1;
        }
        const int pressed = pressedTile_;
        pressedTile_ = -1;
        switch(hit->kind) {
            case HitClose: model_.dispatch(UiAction::CloseMenu); break;
            case HitHelp:
                model_.showInfoToast(helpTextForPage(model_.page()));
                lv_obj_invalidate(diagram_);
                break;
            case HitChannelTab: model_.dispatch(UiAction::SelectChannel, hit->a); break;
            case HitSection: model_.dispatch(UiAction::SelectSection, hit->a); break;
            case HitTile:
                if(pressed == tileToken(hit->a, 0)) {
                    const auto& dialog = model_.dialog();
                    if(hit->a >= 0 && static_cast<std::size_t>(hit->a) < dialog.tiles.size()) {
                        const auto kind = dialog.tiles[static_cast<std::size_t>(hit->a)].kind;
                        if(kind == TileKind::Dropdown) {
                            lastTextTapTile_ = -1;
                            openDropdownTile_ = (openDropdownTile_ == hit->a) ? -1 : hit->a;
                            dropdownPage_ = model_.page();
                            dropdownSection_ = dialog.activeSection;
                            lv_obj_invalidate(dialog_);
                        }
                        else if(kind == TileKind::Value) {
                            lastTextTapTile_ = -1;
                            model_.dispatch(UiAction::TileActivate, hit->a, 0);
                            if(model_.tileUnitKind(hit->a) != ValueUnitKind::None) {
                                openNumericKeypad(hit->a);
                            }
                        }
                        else if(kind == TileKind::Text) {
                            lastTextTapTile_ = -1;
                            openKeyboard(hit->a);
                        }
                        else {
                            lastTextTapTile_ = -1;
                            model_.dispatch(UiAction::TileActivate, hit->a, 0);
                        }
                    }
                }
                break;
            case HitTileDelete:
                if(pressed == tileToken(hit->a, hit->b)) {
                    model_.dispatch(UiAction::TileActivate, hit->a, hit->b);
                }
                break;
            case HitSlotSave:
            case HitSlotRecall:
                if(pressed == tileToken(hit->a, hit->b)) {
                    model_.dispatch(UiAction::TileActivate, hit->a, hit->b);
                }
                break;
            default: break;
        }
    }
    else if(code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        dialogOpacityDrag_ = false;
        sliderDrag_ = -1;
        pressedTile_ = -1;
    }
    refresh();
}

void ScopeView::updateDialogSlider(int tileIndex, int pointerX)
{
    const auto& dialog = model_.dialog();
    if(tileIndex < 0 || static_cast<std::size_t>(tileIndex) >= dialog.tiles.size()) return;
    const DialogTile& tile = dialog.tiles[static_cast<std::size_t>(tileIndex)];
    const int railWidth = dialog.sections.empty() ? 0 : kSectionRailW;
    const int gridX = kDialogArea.x1 + railWidth + 18;
    const int gridWidth = kDialogArea.x2 - 18 - gridX + 1;
    const int columnWidth = (gridWidth - 14) / 2;
    const int x = gridX + tile.column * (columnWidth + 14);
    const int width = tile.columnSpan >= 2 ? gridWidth : columnWidth;
    const int y = kDialogArea.y1 + kDialogHeaderH +
        (dialog.channelTabs.empty() ? 0 : kTabRowH) + 3 + 12 + tile.row * (kTileH + kTileGap);
    const SliderTrack track = sliderTrack(x, y, width);
    const int clampedX = std::clamp(pointerX, track.left, track.right);
    const int percentage = (clampedX - track.left) * 100 / std::max(1, track.right - track.left);
    model_.setDisplayIntensity(tile.title == "Grid intensity", percentage);
}

} // namespace freescope
