#include "scope_view.hpp"

#include <charconv>

#include "ui_draw.hpp"
#include "ui_i18n.hpp"

namespace freescope {
using namespace ui;

namespace {

constexpr int kRow1 = kStatusHeaderH + 6;
constexpr int kRow2 = kStatusHeaderH + 32;
constexpr int kInfoCellX = kStatusX + 330 + 170 + 330;

/* Draws a cell: title strip, body and a seam on the right edge. */
void drawCell(lv_layer_t* layer, int x, int width, const char* title)
{
    fillRect(layer, x, 0, x + width - 1, kStatusHeaderH - 1, slateSteel());
    fillRect(layer, x, kStatusHeaderH, x + width - 1, kToolbarH - 1, deepSlate());
    fillRect(layer, x + width - 1, 0, x + width - 1, kToolbarH - 1, wellSlate());
    drawText(layer, title, x, 2, width, font(FontSize::Tiny), textSecondary(), LV_TEXT_ALIGN_CENTER);
}

void drawSlope(lv_layer_t* layer, int x, int y, bool rising, lv_color_t color)
{
    const int top = y + 2;
    const int bottom = y + 16;
    if(rising) {
        drawLine(layer, x, bottom, x + 6, bottom, color, 2);
        drawLine(layer, x + 6, bottom, x + 12, top, color, 2);
        drawLine(layer, x + 12, top, x + 20, top, color, 2);
    }
    else {
        drawLine(layer, x, top, x + 6, top, color, 2);
        drawLine(layer, x + 6, top, x + 12, bottom, color, 2);
        drawLine(layer, x + 12, bottom, x + 20, bottom, color, 2);
    }
}

} // namespace

void ScopeView::statusInput(lv_event_t* event)
{
    auto* view = static_cast<ScopeView*>(lv_event_get_user_data(event));
    view->onStatusInput(lv_event_get_code(event), pointerOf(event));
}

void ScopeView::onStatusInput(lv_event_code_t code, const lv_point_t& point)
{
    if(code == LV_EVENT_RELEASED && point.y >= 0 && point.y < kToolbarH) {
        if(point.x >= kStatusX && point.x < kStatusX + 330) {
            model_.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Trigger));
        }
        else if(point.x >= kStatusX + 330 && point.x < kStatusX + 500) {
            model_.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Horizontal));
        }
        else if(point.x >= kStatusX + 500 && point.x < kInfoCellX) {
            model_.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Acquisition));
        }
        else if(point.x >= kInfoCellX && point.x < kInfoCellX + 100) {
            infoOpen_ = !infoOpen_;
            if(infoOpen_) model_.markNotificationsRead();
            lv_obj_invalidate(diagram_);
        }
    }
    refresh();
}

void ScopeView::drawStatus(lv_layer_t* layer)
{
    const auto& s = model_.statusHeader();
    const bool zh = model_.isChinese();
    /* Prominent primary values with quiet muted title strips (3-end parity). */
    const lv_font_t* value = font(FontSize::Small, true);
    const lv_font_t* tiny = font(FontSize::Tiny);
    const lv_color_t ink = textPrimary();
    const int ox = kStatusX;
    int x = ox;

    /* Trigger */
    drawCell(layer, x, 330, i18n::tr("Trigger", zh).data());
    const lv_color_t chip = channelColor(s.triggerChannel);
    fillRect(layer, x + 10, kRow1 + 1, x + 38, kRow1 + 21, chip);
    char channel_label[16]{'C'};
    const auto channel_text = std::to_chars(channel_label + 1, channel_label + sizeof(channel_label),
                                            s.triggerChannel + 1);
    drawText(layer, std::string_view(channel_label,
             static_cast<std::size_t>(channel_text.ptr - channel_label)), x + 10, kRow1 + 2,
             29, tiny, hex(0x000000), LV_TEXT_ALIGN_CENTER);
    drawText(layer, i18n::tr(s.triggerType.view(), zh), x + 44, kRow1, 104, value, ink);
    drawText(layer, s.triggerLevel, x + 148, kRow1, 86, value, ink, LV_TEXT_ALIGN_RIGHT);
    drawText(layer, i18n::tr(s.triggerMode.view(), zh), x + 236, kRow1, 84, value, ink, LV_TEXT_ALIGN_RIGHT);
    drawSlope(layer, x + 14, kRow2 + 2, s.triggerRising, textSecondary());
    const lv_color_t stCol = s.triggerState == "Roll" ? triggerCyan()
        : (s.triggerState == "Trig'd" ? runGreen()
        : (s.triggerState == "Stop" ? stopRed() : ink));
    drawText(layer, i18n::tr(s.triggerState.view(), zh), x + 236, kRow2, 84, value, stCol, LV_TEXT_ALIGN_RIGHT);
    x += 330;

    /* Horizontal */
    drawCell(layer, x, 170, i18n::tr("Horizontal", zh).data());
    drawText(layer, s.timePerDiv, x, kRow1, 170, value, ink, LV_TEXT_ALIGN_CENTER);
    drawText(layer, s.horizontalPos, x, kRow2, 170, value, ink, LV_TEXT_ALIGN_CENTER);
    x += 170;

    /* Acquisition */
    drawCell(layer, x, 330, i18n::tr("Acquisition", zh).data());
    drawText(layer, s.sampleRate, x + 14, kRow1, 175, value, ink);
    const auto acqModeLabel = i18n::trDynamic(s.acquisitionMode.view(), zh);
    drawText(layer, acqModeLabel, x + 180, kRow1, 136, value, ink, LV_TEXT_ALIGN_RIGHT);
    drawText(layer, s.recordLength, x + 14, kRow2, 150, value, ink);
    const auto histLabel = i18n::trDynamic(s.history.view(), zh);
    drawText(layer, histLabel, x + 180, kRow2, 136, value, ink, LV_TEXT_ALIGN_RIGHT);
    x += 330;

    /* Info */
    drawCell(layer, x, 100, i18n::tr("Info", zh).data());
    drawIcon(layer, Icon::Bell, x + 44, kRow1 + 22, textSecondary(), 0.9);
    if(s.notificationCount > 0) {
        const lv_color_t badge = s.notificationSeverity == NotificationSeverity::Error ? stopRed() :
            (s.notificationSeverity == NotificationSeverity::Warning ? hex(0xFFEB00) : accent());
        const lv_color_t badgeInk = s.notificationSeverity == NotificationSeverity::Warning ?
            hex(0x000000) : textPrimary();
        fillRect(layer, x + 58, kRow1 + 2, x + 82, kRow1 + 22, badge);
        char count_label[16]{};
        const auto count_text = std::to_chars(count_label, count_label + sizeof(count_label),
                                              s.notificationCount);
        drawText(layer, std::string_view(count_label,
                 static_cast<std::size_t>(count_text.ptr - count_label)), x + 58, kRow1 + 2,
                 25, tiny, badgeInk, LV_TEXT_ALIGN_CENTER);
    }
    x += 100;

    /* Date and time */
    drawCell(layer, x, 130, "");
    drawText(layer, s.date, x, kRow1 - 2, 130, tiny, ink, LV_TEXT_ALIGN_CENTER);
    drawText(layer, s.time, x, kRow2 - 4, 130, value, ink, LV_TEXT_ALIGN_CENTER);
    x += 130;

    /* Freescope mark */
    fillRect(layer, x, 0, ox + 1139, kToolbarH - 1, slateSteel());
    drawLine(layer, x + 18, 54, x + 28, 54, ink, 3);
    drawLine(layer, x + 28, 54, x + 36, 24, ink, 3);
    drawLine(layer, x + 36, 24, x + 46, 62, ink, 3);
    drawLine(layer, x + 46, 62, x + 54, 40, ink, 3);
    drawLine(layer, x + 54, 40, x + 62, 40, ink, 3);
}

} // namespace freescope
