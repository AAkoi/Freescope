#include "scope_view.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "scope_format.hpp"
#include "ui_draw.hpp"
#include "ui_i18n.hpp"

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
    if((mask & (1U << kChannelCount)) != 0U) {
        return kChannelCount;
    }
    return selected;
}

std::string_view shortMeasurementName(MeasurementType type)
{
    switch(type) {
        case MeasurementType::Frequency: return "Freq";
        case MeasurementType::Period: return "Per";
        case MeasurementType::PeakToPeak: return "Vpp";
        case MeasurementType::Maximum: return "Max";
        case MeasurementType::Minimum: return "Min";
        case MeasurementType::Amplitude: return "Amp";
        case MeasurementType::Rms: return "RMS";
        case MeasurementType::Mean: return "Mean";
        case MeasurementType::RiseTime: return "Rise";
        case MeasurementType::FallTime: return "Fall";
        case MeasurementType::DutyCycle: return "Duty";
        case MeasurementType::PulseWidth: return "Width";
    }
    return "";
}

FixedString<63> formatResultMetric(MeasurementType type, double value)
{
    FixedString<63> out;
    if(!std::isfinite(value)) return FixedString<63>("---");
    const double av = std::abs(value);
    switch(type) {
        case MeasurementType::Frequency: return format::frequency(value);
        case MeasurementType::Period:
        case MeasurementType::RiseTime:
        case MeasurementType::FallTime:
        case MeasurementType::PulseWidth:
            if(av == 0.0 || av >= 1.0) out.format("%.4g s", value == 0.0 ? 0.0 : value);
            else if(av >= 1e-3) out.format("%.4g ms", value * 1e3);
            else if(av >= 1e-6) out.format("%.4g " u8"\u00B5s", value * 1e6);
            else out.format("%.4g ns", value * 1e9);
            return out;
        case MeasurementType::DutyCycle:
            out.format("%.1f%%", value * 100.0);
            return out;
        case MeasurementType::PeakToPeak:
        case MeasurementType::Maximum:
        case MeasurementType::Minimum:
        case MeasurementType::Amplitude:
        case MeasurementType::Rms:
        case MeasurementType::Mean:
            if(av == 0.0 || av >= 1.0) out.format("%.4g V", value == 0.0 ? 0.0 : value);
            else if(av >= 1e-3) out.format("%.4g mV", value * 1e3);
            else out.format("%.4g " u8"\u00B5V", value * 1e6);
            return out;
    }
    return {};
}

} // namespace

int ScopeView::resultTableHeight() const
{
    return (model_.resultTableVisible() ? kResultTableH : 0) +
        (model_.busConfig().enabled ? kBusTableH : 0);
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
    drawBusRibbon(layer, busRibbonArea(g));
    drawOverlays(layer, g);
    drawTabs(layer, g);
    drawDropPreview(layer, g);
    drawResultTable(layer);
    drawBusTable(layer);
    drawToast(layer);
    drawNotificationPopover(layer);
    drawHostConnectionPopover(layer);
}

void ScopeView::drawToast(lv_layer_t* layer)
{
    const ToastState& toast = model_.toastState();
    if(!toast.visible) return;
    constexpr int width = 560;
    constexpr int height = 48;
    const int x = (kScreenW - width) / 2;
    const int bottomLimit = kSignalBarY - resultTableHeight();
    const int y = bottomLimit - height - 14;
    fillRect(layer, x, y, x + width - 1, y + height - 1, deepSlate());
    fillRect(layer, x, y, x + 5, y + height - 1, accent());
    const auto txt = i18n::trDynamic(toast.text.view(), model_.isChinese());
    drawText(layer, txt, x + 20, y + 13, width - 40, font(FontSize::Small), textPrimary());
    diagramHits_.push_back({{x, y, x + width - 1, y + height - 1}, HitToast, 0, 0});
}

void ScopeView::drawNotificationPopover(lv_layer_t* layer)
{
    if(!infoOpen_) return;
    const bool zh = model_.isChinese();
    constexpr int width = 420;
    constexpr int headerHeight = 42;
    constexpr int rowHeight = 48;
    const int x = kStatusX + 330 + 170 + 330 + 100 - width;
    const int y = kDiagramY;
    const auto& items = model_.notifications();
    const std::size_t visible = std::min<std::size_t>(items.size(), 6);
    const int height = headerHeight + std::max(1, static_cast<int>(visible)) * rowHeight;
    fillRect(layer, x, y, x + width - 1, y + height - 1, wellSlate());
    strokeRect(layer, x, y, x + width - 1, y + height - 1, deepSlate(), 1);
    fillRect(layer, x, y, x + width - 1, y + headerHeight - 1, deepSlate());
    drawText(layer, i18n::tr("Notifications", zh), x + 16, y + 11, 220, font(FontSize::Small, true), textPrimary());
    const int clearX = x + width - 94;
    fillRect(layer, clearX, y + 6, x + width - 7, y + headerHeight - 7, slateSteel());
    drawText(layer, i18n::tr("Clear", zh), clearX, y + 10, 87, font(FontSize::Tiny), textPrimary(), LV_TEXT_ALIGN_CENTER);
    diagramHits_.push_back({{x, y, x + width - 1, y + height - 1}, HitInfoPanel, 0, 0});
    diagramHits_.push_back({{clearX, y + 6, x + width - 7, y + headerHeight - 7}, HitInfoClear, 0, 0});

    if(items.empty()) {
        drawText(layer, i18n::tr("No notifications", zh), x + 16, y + headerHeight + 16, width - 32,
                 font(FontSize::Small), textSecondary());
        return;
    }
    for(std::size_t row = 0; row < visible; ++row) {
        const NotificationItem& item = items[items.size() - 1 - row];
        const int rowY = y + headerHeight + static_cast<int>(row) * rowHeight;
        const lv_color_t severityColor = item.severity == NotificationSeverity::Error ? stopRed() :
            (item.severity == NotificationSeverity::Warning ? hex(0xFFEB00) : accent());
        const std::string_view severityLabel = item.severity == NotificationSeverity::Error ? "Error" :
            (item.severity == NotificationSeverity::Warning ? "Warn" : "Info");
        fillRect(layer, x + 10, rowY + 8, x + 13, rowY + rowHeight - 9, severityColor);
        drawText(layer, i18n::tr(severityLabel, zh), x + 20, rowY + 15, 42, font(FontSize::Tiny), textSecondary());
        char timestamp[24]{};
        std::snprintf(timestamp, sizeof(timestamp), "%.0f s", item.timestampSeconds);
        drawText(layer, timestamp, x + 64, rowY + 15, 54, font(FontSize::Tiny), textSecondary());
        const auto itemTxt = i18n::trDynamic(item.text.view(), zh);
        drawText(layer, itemTxt, x + 126, rowY + 13, width - 138, font(FontSize::Small), textPrimary());
        if(row + 1 < visible) {
            drawLine(layer, x + 14, rowY + rowHeight - 1, x + width - 14,
                     rowY + rowHeight - 1, deepSlate(), 1);
        }
    }
}

void ScopeView::drawHostConnectionPopover(lv_layer_t* layer)
{
    if(!hostPanelOpen_ || !hostBadge_.visible) return;
    constexpr int width = 460;
    const bool usb3Mode = (hostBadge_.modeIndex == 3);
    const int height = usb3Mode ? 336 : 312;
    const int x = kScreenW - width - 12;
    const int y = kDiagramY + kTabH + 10;
    const int x2 = x + width - 1;
    const int y2 = y + height - 1;

    fillRect(layer, x, y, x2, y2, wellSlate());
    strokeRect(layer, x, y, x2, y2, seam(), 1);
    fillRect(layer, x, y, x2, y + 40, deepSlate());
    const lv_color_t dot = !hostBadge_.liveMode
                               ? textSecondary()
                               : (hostBadge_.connected
                                      ? runGreen()
                                      : (hostBadge_.warning ? hex(0xFFEB00) : stopRed()));
    fillRect(layer, x + 14, y + 15, x + 23, y + 24, dot);
    drawText(layer, "Host Connection", x + 32, y + 10, 260, font(FontSize::Small, true), textPrimary());
    const int closeX = x2 - 42;
    fillRect(layer, closeX, y + 7, x2 - 8, y + 33, slateSteel());
    drawIcon(layer, Icon::Close, closeX + 17, y + 20, textPrimary(), 0.5);

    diagramHits_.push_back({{x, y, x2, y2}, HitHostPanel, 0, 0});
    diagramHits_.push_back({{closeX, y + 7, x2 - 8, y + 33}, HitHostPanelClose, 0, 0});

    /* Row 1: Transport Mode selector (Sim / Mock / TCP / USB3) */
    const int modeY = y + 52;
    drawText(layer, "Mode", x + 16, modeY + 8, 60, font(FontSize::Tiny), textSecondary());
    constexpr std::array<const char*, 4> kModes{"Sim", "Mock", "TCP", "USB3"};
    const int modeStartX = x + 82;
    const int modeW = 86;
    for(int m = 0; m < 4; ++m) {
        const int mx = modeStartX + m * (modeW + 6);
        const bool sel = (hostBadge_.modeIndex == m);
        fillRect(layer, mx, modeY, mx + modeW - 1, modeY + 34, sel ? slateSteel() : duskSlate());
        strokeRect(layer, mx, modeY, mx + modeW - 1, modeY + 34, sel ? accent() : seam(), 1);
        if(sel) fillRect(layer, mx, modeY + 32, mx + modeW - 1, modeY + 34, accent());
        drawText(layer, kModes[static_cast<std::size_t>(m)], mx, modeY + 8, modeW,
                 font(FontSize::Small, sel), textPrimary(), LV_TEXT_ALIGN_CENTER);
        diagramHits_.push_back({{mx, modeY, mx + modeW - 1, modeY + 34}, HitHostMode, m, 0});
    }

    if(usb3Mode) {
        /* Row 2 (USB3): Backend target selector (Virtual CH32 v3 vs Hardware CH32) */
        const int tgtY = y + 100;
        drawText(layer, "USB3 Dev", x + 16, tgtY + 8, 66, font(FontSize::Tiny), textSecondary());
        constexpr std::array<const char*, 2> kUsb3Labels{"Virtual CH32 v3", "Hardware CH32"};
        const bool isVirtualTarget = (hostBadge_.usb3Target == "virtual://ch32-v3");
        for(int p = 0; p < 2; ++p) {
            const int px1 = x + 82 + p * 184;
            const int pw = 176;
            const bool activeTgt = (p == 0 ? isVirtualTarget : !isVirtualTarget);
            fillRect(layer, px1, tgtY, px1 + pw - 1, tgtY + 32, activeTgt ? slateSteel() : duskSlate());
            strokeRect(layer, px1, tgtY, px1 + pw - 1, tgtY + 32, activeTgt ? accent() : seam(), 1);
            drawText(layer, kUsb3Labels[static_cast<std::size_t>(p)], px1, tgtY + 7, pw,
                     font(FontSize::Tiny, activeTgt), textPrimary(), LV_TEXT_ALIGN_CENTER);
            diagramHits_.push_back({{px1, tgtY, px1 + pw - 1, tgtY + 32}, HitHostUsb3Preset, p, 0});
        }

        /* Row 3 (USB3): 10 Mpts Resumable Deep Export + Virtual Hot-Unplug Drill */
        const int expY = y + 142;
        drawText(layer, "Deep/Test", x + 16, expY + 7, 66, font(FontSize::Tiny), textSecondary());
        const bool canExp = hostBadge_.usb3CanExport && !hostBadge_.usb3Exporting;
        const int ex1 = x + 82;
        const int exW = 196;
        fillRect(layer, ex1, expY, ex1 + exW - 1, expY + 30,
                 hostBadge_.usb3Exporting ? accent() : (canExp ? slateSteel() : duskSlate()));
        strokeRect(layer, ex1, expY, ex1 + exW - 1, expY + 30, canExp ? accent() : seam(), 1);
        drawText(layer, hostBadge_.usb3Exporting
                            ? "Exporting 10M..."
                            : (hostBadge_.usb3ExportResumable ? "Resume 10M (.bin/.csv)"
                                                               : "Export 10M (.bin/.csv)"),
                 ex1, expY + 6, exW, font(FontSize::Tiny, canExp || hostBadge_.usb3Exporting),
                 (canExp || hostBadge_.usb3Exporting) ? textPrimary() : textDisabled(), LV_TEXT_ALIGN_CENTER);
        diagramHits_.push_back({{ex1, expY, ex1 + exW - 1, expY + 30}, HitHostUsb3Export, 0, 0});

        const int unpX = ex1 + exW + 10;
        const int unpW = 154;
        fillRect(layer, unpX, expY, unpX + unpW - 1, expY + 30,
                 hostBadge_.usb3CanSimulateUnplug ? slateSteel() : duskSlate());
        strokeRect(layer, unpX, expY, unpX + unpW - 1, expY + 30, seam(), 1);
        drawText(layer, "Hot-Unplug Sim", unpX, expY + 6, unpW, font(FontSize::Tiny),
                 hostBadge_.usb3CanSimulateUnplug ? textPrimary() : textDisabled(), LV_TEXT_ALIGN_CENTER);
        diagramHits_.push_back({{unpX, expY, unpX + unpW - 1, expY + 30}, HitHostUsb3Unplug, 0, 0});
    }
    else {
        /* Row 2: Target IP & Ports (editable via on-screen keyboard + quick presets) */
        const int ipY = y + 100;
        drawText(layer, "Target IP", x + 16, ipY + 8, 66, font(FontSize::Tiny), textSecondary());
        const int ipBoxX = x + 82;
        const int ipBoxW = 196;
        fillRect(layer, ipBoxX, ipY, ipBoxX + ipBoxW - 1, ipY + 34, inkSlate());
        strokeRect(layer, ipBoxX, ipY, ipBoxX + ipBoxW - 1, ipY + 34, accent(), 1);
        drawText(layer, hostBadge_.hostIp, ipBoxX + 10, ipY + 8, ipBoxW - 20, font(FontSize::Small), textPrimary());
        diagramHits_.push_back({{ipBoxX, ipY, ipBoxX + ipBoxW - 1, ipY + 34}, HitHostIpEdit, 0, 0});

        char portBuf[32]{};
        std::snprintf(portBuf, sizeof(portBuf), ":%u / :%u",
                      static_cast<unsigned>(hostBadge_.ctrlPort),
                      static_cast<unsigned>(hostBadge_.dataPort));
        drawText(layer, portBuf, ipBoxX + ipBoxW + 10, ipY + 9, 150, font(FontSize::Tiny), textSecondary());

        /* Row 3: Quick IP presets */
        const int preY = y + 144;
        drawText(layer, "Presets", x + 16, preY + 6, 64, font(FontSize::Tiny), textSecondary());
        constexpr std::array<const char*, 2> kPresets{"192.168.2.1", "127.0.0.1"};
        for(int p = 0; p < 2; ++p) {
            const int px1 = x + 82 + p * 144;
            const int pw = 136;
            const bool activeIp = (hostBadge_.hostIp == kPresets[static_cast<std::size_t>(p)]);
            fillRect(layer, px1, preY, px1 + pw - 1, preY + 28, activeIp ? slateSteel() : duskSlate());
            strokeRect(layer, px1, preY, px1 + pw - 1, preY + 28, activeIp ? accent() : seam(), 1);
            drawText(layer, kPresets[static_cast<std::size_t>(p)], px1, preY + 5, pw,
                     font(FontSize::Tiny, activeIp), textPrimary(), LV_TEXT_ALIGN_CENTER);
            diagramHits_.push_back({{px1, preY, px1 + pw - 1, preY + 28}, HitHostIpPreset, p, 0});
        }
    }

    /* Row 4: Telemetry & Recording / Export status box */
    const int telY = y + 184;
    const int telH = usb3Mode ? 84 : 60;
    fillRect(layer, x + 14, telY, x2 - 14, telY + telH, inkSlate());
    strokeRect(layer, x + 14, telY, x2 - 14, telY + telH, deepSlate(), 1);
    drawText(layer, hostBadge_.idnText.empty() ? hostBadge_.detailText : hostBadge_.idnText,
             x + 24, telY + 7, width - 48, font(FontSize::Tiny, true), textPrimary());
    drawText(layer, hostBadge_.statsText.empty() ? hostBadge_.detailText : hostBadge_.statsText,
             x + 24, telY + 32, width - 48, font(FontSize::Tiny), textSecondary());
    if(usb3Mode && !hostBadge_.usb3ExportText.empty()) {
        drawText(layer, hostBadge_.usb3ExportText,
                 x + 24, telY + 56, width - 48, font(FontSize::Tiny), accent());
    }

    /* Row 5: Action buttons (Connect/Reconnect, Fallback Sim, Record .fsw) */
    const int actY = usb3Mode ? (y + 282) : (y + 258);
    const int btnW = 136;
    const int b1x = x + 16;
    const int b2x = b1x + btnW + 10;
    const int b3x = b2x + btnW + 10;

    fillRect(layer, b1x, actY, b1x + btnW - 1, actY + 38, accent());
    drawText(layer, hostBadge_.liveMode ? "Reconnect" : "Connect", b1x, actY + 10, btnW,
             font(FontSize::Small, true), textPrimary(), LV_TEXT_ALIGN_CENTER);
    diagramHits_.push_back({{b1x, actY, b1x + btnW - 1, actY + 38}, HitHostReconnect, 0, 0});

    fillRect(layer, b2x, actY, b2x + btnW - 1, actY + 38, hostBadge_.liveMode ? slateSteel() : duskSlate());
    strokeRect(layer, b2x, actY, b2x + btnW - 1, actY + 38, seam(), 1);
    drawText(layer, "Fallback Sim", b2x, actY + 10, btnW, font(FontSize::Small),
             hostBadge_.liveMode ? textPrimary() : textDisabled(), LV_TEXT_ALIGN_CENTER);
    diagramHits_.push_back({{b2x, actY, b2x + btnW - 1, actY + 38}, HitHostFallbackSim, 0, 0});

    const lv_color_t recBg = hostBadge_.recording ? stopRed() : (hostBadge_.canRecord ? slateSteel() : duskSlate());
    fillRect(layer, b3x, actY, b3x + btnW - 1, actY + 38, recBg);
    strokeRect(layer, b3x, actY, b3x + btnW - 1, actY + 38, hostBadge_.recording ? stopRed() : seam(), 1);
    drawText(layer, hostBadge_.recording ? "Stop REC" : "Record .fsw", b3x, actY + 10, btnW,
             font(FontSize::Small, hostBadge_.recording),
             hostBadge_.canRecord ? textPrimary() : textDisabled(), LV_TEXT_ALIGN_CENTER);
    diagramHits_.push_back({{b3x, actY, b3x + btnW - 1, actY + 38}, HitHostRecord, 0, 0});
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
    const lv_color_t ink = mask == 0U ? textSecondary()
                                      : (primary == kChannelCount ? mathTeal() : channelColor(primary));
    const lv_font_t* tiny = font(FontSize::Tiny);
    for(int j = 0; j <= 10; ++j) {
        const int y = std::clamp(a.y1 + j * h / 10 - 10, a.y1 + 2, a.y2 - 24);
        drawText(layer, model_.verticalTickLabel(primary, 5 - j), a.x1 + 8, y, kAxisGutter, tiny, ink);
    }
    for(int i = 1; i < 10; ++i) {
        const auto hLabel = model_.horizontalTickLabelFor(primary, i);
        const int tx = a.x1 + i * w / 10;
        const int lw = std::min(100, textWidth(hLabel, tiny) + 8);
        const int lx = std::clamp(tx - lw / 2, static_cast<int>(a.x1 + kAxisGutter + 2),
                                  static_cast<int>(a.x2 - lw - 2));
        fillRect(layer, lx, a.y2 - 24, lx + lw - 1, a.y2 - 4, hex(0x000000), LV_OPA_80);
        drawText(layer, hLabel, lx, a.y2 - 24, lw, tiny, ink, LV_TEXT_ALIGN_CENTER);
    }

    drawTraces(layer, slot);
    drawMarkers(layer, a, mask, slot);
    if(!model_.isUnifiedTimebaseMode() && mask != 0U) {
        FixedString<63> tbBadge = format::time(model_.channelSecondsPerDivision(primary));
        tbBadge.append("/div");
        const int bw = textWidth(tbBadge, tiny) + 14;
        const int bx2 = a.x2 - 8;
        const int bx1 = bx2 - bw + 1;
        const bool hasZoomInset = (slot == selectedPaneSlot(g) && model_.zoomState().active);
        const int by2 = hasZoomInset ? (a.y2 - (a.y2 - a.y1) * 30 / 100 - 6) : (a.y2 - 28);
        const int by1 = by2 - 20;
        if(bx1 > a.x1 + kAxisGutter + 4 && by1 > a.y1 + 36) {
            fillRect(layer, bx1, by1, bx2, by2, hex(0x0C1318), LV_OPA_80);
            strokeRect(layer, bx1, by1, bx2, by2, ink, 1);
            drawText(layer, tbBadge, bx1 + 4, by1 + 1, bw - 8, tiny, ink, LV_TEXT_ALIGN_CENTER);
        }
    }

    /* Zoom pane: DESIGN §7 item 7.  When zoom is active the pane containing the
       selected channel gives up its lower strip to a magnified copy of the
       selected window, framed in Pale Steel with corner grips and Y/X ticks. */
    if(slot == selectedPaneSlot(g) && model_.zoomState().active) {
        const double mainT0 = model_.screenTime(0.0);
        const double mainSpan = model_.screenTime(1.0) - mainT0;
        const double zoomStartFraction = (model_.zoomScreenTime(0.0) - mainT0) / mainSpan;
        const double zoomEndFraction = (model_.zoomScreenTime(1.0) - mainT0) / mainSpan;
        const int windowLeft = a.x1 + static_cast<int>(std::lround(zoomStartFraction * (a.x2 - a.x1)));
        const int windowRight = a.x1 + static_cast<int>(std::lround(zoomEndFraction * (a.x2 - a.x1)));
        fillRect(layer, windowLeft, a.y1 + 1, windowRight, a.y2 - 1, cursorSteel(),
                 static_cast<lv_opa_t>(64));
        drawLine(layer, windowLeft, a.y1 + 1, windowLeft, a.y2 - 1, cursorSteel(), 2,
                 static_cast<lv_opa_t>(192));
        drawLine(layer, windowRight, a.y1 + 1, windowRight, a.y2 - 1, cursorSteel(), 2,
                 static_cast<lv_opa_t>(192));
        fillRect(layer, windowLeft - 5, a.y1 + 12, windowLeft + 5, a.y1 + 28, cursorSteel());
        fillRect(layer, windowRight - 5, a.y1 + 12, windowRight + 5, a.y1 + 28, cursorSteel());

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
        drawLine(layer, z.x1, z.y1 + zh / 2, z.x2, z.y1 + zh / 2, gridAxis(), 1, LV_OPA_70);
        drawLine(layer, z.x1 + zw / 2, z.y1, z.x1 + zw / 2, z.y2, gridAxis(), 1, LV_OPA_70);
        strokeRect(layer, z.x1, z.y1, z.x2, z.y2, cursorSteel(), 2);
        /* Corner grips. */
        for(int corner = 0; corner < 4; ++corner) {
            const int gx = (corner & 1) == 0 ? z.x1 : z.x2;
            const int gy = (corner & 2) == 0 ? z.y1 : z.y2;
            fillRect(layer, gx - 3, gy - 3, gx + 3, gy + 3, cursorSteel());
        }
        /* Magnify the visible window: the zoom pane spans the selected
           widthFraction of the main trace, so it always shows fewer cycles. */
        const double rows = static_cast<double>(zh);
        for(std::size_t ch = 0; ch < kTraceCount; ++ch) {
            const bool isMath = (ch == kChannelCount);
            const bool enabled = isMath ? (model_.mathEnabled() && model_.mathOperation() != MathOperation::Fft)
                                        : model_.channels()[ch].enabled;
            if((mask & (1U << ch)) == 0U || !enabled) {
                continue;
            }
            const lv_color_t color = isMath ? mathTeal() : channelColor(ch);
            int previousX = -1;
            int previousY = 0;
            for(int px = 0; px <= zw; px += 2) {
                const double fraction = static_cast<double>(px) / static_cast<double>(zw);
                const double volts = model_.sampleVoltage(ch, model_.zoomScreenTime(fraction));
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
        /* Y-axis voltage tick labels inside Zoom inset (in primary channel color). */
        const int yTicks5[5] = {1, 3, 5, 7, 8};
        const int yTicks3[3] = {1, 5, 8};
        const int* yTickList = (zh >= 165) ? yTicks5 : yTicks3;
        const int yTickCount = (zh >= 165) ? 5 : 3;
        for(int k = 0; k < yTickCount; ++k) {
            const int j = yTickList[k];
            const int ty = std::clamp<int>(z.y1 + j * zh / 10 - 9, z.y1 + 2, std::max<int>(z.y1 + 2, z.y2 - 42));
            const auto yLbl = model_.verticalTickLabel(primary, 5 - j);
            const int yw = std::min<int>(kAxisGutter, textWidth(yLbl, tiny) + 6);
            fillRect(layer, z.x1 + 4, ty, z.x1 + 4 + yw, ty + 18, hex(0x000000), LV_OPA_80);
            drawText(layer, yLbl, z.x1 + 6, ty, kAxisGutter, tiny, ink);
        }
        FixedString<63> label("Zoom ");
        label.append(format::time(model_.zoomSecondsPerDivision()));
        label.append("/div  Pos ");
        label.append(format::time(model_.zoomScreenTime(0.5)));
        const int zoomHdrX = z.x1 + kAxisGutter + 8;
        const int zoomHdrW = std::max(80, static_cast<int>(z.x2 - zoomHdrX - 8));
        drawText(layer, label, zoomHdrX, z.y1 + 3, std::min(360, zoomHdrW), font(FontSize::Tiny), cursorSteel());
        for(int tick = 0; tick <= 10; tick += 2) {
            const double fraction = static_cast<double>(tick) / 10.0;
            const auto time = format::time(model_.zoomScreenTime(fraction));
            const int tickX = z.x1 + tick * zw / 10;
            drawLine(layer, tickX, z.y2 - 31, tickX, z.y2 - 26, gridAxis(), 1);
            const int minLabelX = (tick == 0) ? static_cast<int>(z.x1 + kAxisGutter + 2) : static_cast<int>(z.x1);
            const int labelX = std::clamp(tickX - 52, minLabelX, static_cast<int>(z.x2 - 103));
            drawText(layer, time, labelX, z.y2 - 25, 104, font(FontSize::Tiny), textSecondary(),
                     LV_TEXT_ALIGN_CENTER);
        }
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
    const bool zh = model_.isChinese();
    for(std::size_t i = 0; i < sets.size(); ++i) {
        const bool on = i == active;
        const bool closable = sets.size() > 1;
        const auto tabName = i18n::trDynamic(sets[i].name.view(), zh);
        const int labelW = textWidth(tabName, font(FontSize::Small)) + 12;
        const int width = labelW + 32 + (closable ? 34 : 0);
        fillRect(layer, x, y, x + width - 1, y + kTabH - 1, on ? slateSteel() : duskSlate());
        if(on) {
            fillRect(layer, x, y + kTabH - 3, x + width - 1, y + kTabH - 1, accent());
        }
        drawText(layer, tabName, x + 16, y + 4, labelW, font(FontSize::Small),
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

    /* Lightweight PC Host data-source / connection badge (right-aligned in diagram tab strip). */
    if(hostBadge_.visible) {
        int right = g.bounds.x2 - 12;
        if(hostBadge_.canRecord || hostBadge_.recording) {
            constexpr int recW = 68;
            const int rx1 = right - recW + 1;
            const lv_color_t recBg = hostBadge_.recording ? stopRed() : duskSlate();
            fillRect(layer, rx1, y, right, y + kTabH - 1, recBg);
            strokeRect(layer, rx1, y, right, y + kTabH - 1, hostBadge_.recording ? stopRed() : seam(), 1);
            drawText(layer, hostBadge_.recording ? "STOP" : "REC", rx1, y + 5, recW,
                     font(FontSize::Tiny, true), textPrimary(), LV_TEXT_ALIGN_CENTER);
            diagramHits_.push_back({{rx1, y, right, y + kTabH - 1}, HitHostRecord, 0, 0});
            right = rx1 - 6;
        }

        const auto modeLbl = i18n::trDynamic(hostBadge_.modeLabel, zh);
        const auto detailLbl = i18n::trDynamic(hostBadge_.detailText, zh);
        std::string badgeText(modeLbl.view());
        if(!detailLbl.empty()) {
            badgeText += "  ";
            badgeText += detailLbl.view();
        }
        const int textW = textWidth(badgeText, font(FontSize::Tiny));
        const int pillW = std::clamp(textW + 44, 120, std::max(120, right - (x + 56)));
        const int bx1 = right - pillW + 1;
        if(bx1 > x + 48) {
            const lv_color_t bg = hostBadge_.liveMode ? slateSteel() : duskSlate();
            const lv_color_t dot = !hostBadge_.liveMode
                                       ? textSecondary()
                                       : (hostBadge_.connected
                                              ? runGreen()
                                              : (hostBadge_.warning ? hex(0xFFEB00) : stopRed()));
            fillRect(layer, bx1, y, right, y + kTabH - 1, bg);
            fillRect(layer, bx1, y + kTabH - 2, right, y + kTabH - 1,
                     hostBadge_.liveMode ? dot : seam());
            /* Status indicator dot */
            fillRect(layer, bx1 + 10, y + 10, bx1 + 19, y + 19, dot);
            drawText(layer, badgeText, bx1 + 26, y + 5, pillW - 30, font(FontSize::Tiny),
                     textPrimary());
            diagramHits_.push_back({{bx1, y, right, y + kTabH - 1}, HitHostToggle, 0, 0});
        }
    }
}

void ScopeView::drawResultTable(lv_layer_t* layer)
{
    const auto& table = model_.resultTable();
    if(!table.visible) {
        return;
    }
    const bool zh = model_.isChinese();
    constexpr int kStrip = kResultTabH;
    const int top = kDiagramY + kDiagramH - kResultTableH;
    const int usableRight = model_.menuOpen() ? (kDialogArea.x1 - 8) : (kScreenW - 8);
    fillRect(layer, 0, top, kScreenW - 1, kSignalBarY - 1, resultBlack());
    fillRect(layer, 0, top, kScreenW - 1, top + kStrip - 1, duskSlate());

    constexpr int firstTabW = kResultTab1W;
    constexpr int secondTabW = kResultTab2W;
    fillRect(layer, 0, top, firstTabW - 1, top + kStrip - 1,
             statisticsTab_ ? duskSlate() : slateSteel());
    fillRect(layer, firstTabW, top, firstTabW + secondTabW - 1, top + kStrip - 1,
             statisticsTab_ ? slateSteel() : duskSlate());
    fillRect(layer, statisticsTab_ ? firstTabW : 0, top + kStrip - 2,
             (statisticsTab_ ? firstTabW : 0) + (statisticsTab_ ? secondTabW : firstTabW) - 1,
             top + kStrip - 1, accent());
    drawText(layer, i18n::tr("Measure", zh), 0, top + (kStrip - 20) / 2, firstTabW, font(FontSize::Small),
             statisticsTab_ ? textSecondary() : textPrimary(), LV_TEXT_ALIGN_CENTER);
    drawText(layer, i18n::tr("Statistics", zh), firstTabW, top + (kStrip - 20) / 2, secondTabW, font(FontSize::Small),
             statisticsTab_ ? textPrimary() : textSecondary(), LV_TEXT_ALIGN_CENTER);

    const auto& configured = model_.measurementResults();
    const int bodyTop = top + kStrip + 4;
    if(statisticsTab_) {
        if(configured.empty()) {
            drawText(layer, i18n::tr("No configured measurements (click Add measurement in Measurement menu)", zh),
                     16, bodyTop + 14, usableRight - 24, font(FontSize::Tiny), textSecondary());
            return;
        }
        const std::size_t totalPages = (configured.size() + 1U) / 2U;
        const std::size_t page = static_cast<std::size_t>(std::clamp<int>(
            statsPage_, 0, std::max(0, static_cast<int>(totalPages) - 1)));
        if(totalPages > 1U) {
            constexpr int btnW = 44;
            const int ctrlRight = usableRight - 4;
            const int nextX = ctrlRight - btnW;
            const int lblX = nextX - 56;
            const int prevX = lblX - btnW;
            fillRect(layer, prevX, top, prevX + btnW - 1, top + kStrip - 1,
                     page > 0 ? slateSteel() : duskSlate());
            fillRect(layer, nextX, top, nextX + btnW - 1, top + kStrip - 1,
                     page + 1U < totalPages ? slateSteel() : duskSlate());
            drawText(layer, "<", prevX, top + (kStrip - 20) / 2, btnW, font(FontSize::Small, true),
                     page > 0 ? textPrimary() : textDisabled(), LV_TEXT_ALIGN_CENTER);
            drawText(layer, ">", nextX, top + (kStrip - 20) / 2, btnW, font(FontSize::Small, true),
                     page + 1U < totalPages ? textPrimary() : textDisabled(), LV_TEXT_ALIGN_CENTER);
            FixedString<16> pg;
            pg.format("%u/%u", static_cast<unsigned>(page + 1U), static_cast<unsigned>(totalPages));
            drawText(layer, pg, lblX, top + (kStrip - 18) / 2, 56, font(FontSize::Tiny), textSecondary(), LV_TEXT_ALIGN_CENTER);
            diagramHits_.push_back({{prevX, top, prevX + btnW - 1, top + kStrip - 1}, HitStatsPrev, 0, 0});
            diagramHits_.push_back({{nextX, top, nextX + btnW - 1, top + kStrip - 1}, HitStatsNext, 0, 0});
        }
        /* Real tabular statistics view: Item | Curr | Mean | Min | Max | StdDev | N */
        const int colW = std::max(100, (usableRight - 24) / 7);
        const char* headers[7] = {"Item", "Current", "Mean", "Min", "Max", "StdDev", "Count"};
        for(int c = 0; c < 7; ++c) {
            drawText(layer, i18n::tr(headers[c], zh), 12 + c * colW, bodyTop, colW - 6, font(FontSize::Tiny),
                     textSecondary(), c == 0 ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_RIGHT);
        }
        drawLine(layer, 12, bodyTop + 19, usableRight - 12, bodyTop + 19, deepSlate(), 1);
        const std::size_t startIdx = page * 2U;
        const std::size_t maxRows = std::min<std::size_t>(configured.size() - startIdx, 2U);
        for(std::size_t row = 0; row < maxRows; ++row) {
            const auto& r = configured[startIdx + row];
            const int ry = bodyTop + 21 + static_cast<int>(row) * 20;
            FixedString<31> itemLabel;
            if(r.source < kChannelCount) {
                itemLabel.format("C%u ", static_cast<unsigned>(r.source + 1));
            }
            else {
                itemLabel = "M1 ";
            }
            itemLabel.append(i18n::tr(shortMeasurementName(r.type), zh));
            const lv_color_t chCol = r.source < kChannelCount ? channelColor(r.source) : mathTeal();
            drawText(layer, itemLabel, 12, ry, colW - 6, font(FontSize::Tiny, true), chCol);
            const auto curr = r.valid ? formatResultMetric(r.type, r.current) : FixedString<63>("---");
            const auto mean = (r.valid && r.count > 0) ? formatResultMetric(r.type, r.mean) : FixedString<63>("---");
            const auto minV = (r.valid && r.count > 0) ? formatResultMetric(r.type, r.minimum) : FixedString<63>("---");
            const auto maxV = (r.valid && r.count > 0) ? formatResultMetric(r.type, r.maximum) : FixedString<63>("---");
            const auto stdV = (r.valid && r.count > 1) ? formatResultMetric(r.type, r.standardDeviation) : FixedString<63>("---");
            FixedString<23> cnt;
            cnt.format("%llu", static_cast<unsigned long long>(r.count));
            const std::array<std::string_view, 6> vals{
                curr.view(), mean.view(), minV.view(), maxV.view(), stdV.view(), cnt.view(),
            };
            for(int c = 0; c < 6; ++c) {
                const bool inv = vals[static_cast<std::size_t>(c)] == "---";
                drawText(layer, vals[static_cast<std::size_t>(c)], 12 + (c + 1) * colW, ry, colW - 6,
                         font(FontSize::Tiny, c == 0), inv ? textDisabled() : textPrimary(),
                         LV_TEXT_ALIGN_RIGHT);
            }
        }
        return;
    }

    /* Measure tab: crisp 2-row compact grid constrained to the visible width left of any open menu. */
    struct CompactCell {
        FixedString<24> label;
        FixedString<48> value;
        lv_color_t labelColor;
    };
    std::array<CompactCell, 16> items{};
    std::size_t itemCount = 0;
    const auto pushItem = [&](std::string_view lbl, std::string_view val, lv_color_t col) {
        if(itemCount < items.size()) {
            items[itemCount].label = lbl;
            items[itemCount].value = (val.empty() || val == "Invalid") ? "---" : val;
            items[itemCount].labelColor = col;
            ++itemCount;
        }
    };

    if(!configured.empty()) {
        for(const auto& r : configured) {
            FixedString<24> lbl;
            if(r.source < kChannelCount) {
                lbl.format("C%u ", static_cast<unsigned>(r.source + 1));
            }
            else {
                lbl = "M1 ";
            }
            lbl.append(i18n::tr(shortMeasurementName(r.type), zh));
            const auto val = r.valid ? formatResultMetric(r.type, r.current) : FixedString<63>("---");
            const lv_color_t col = r.source < kChannelCount ? channelColor(r.source) : mathTeal();
            pushItem(lbl.view(), val.view(), col);
        }
        if(model_.cursorsEnabled()) {
            for(const auto& cell : table.cells) {
                const auto k = cell.first.view();
                if(k == "X1" || k == "X2" || k == u8"\u0394x" || k == "1/\u0394x" ||
                   k == "Y1" || k == "Y2" || k == u8"\u0394y") {
                    pushItem(k, cell.second.view(), cursorSteel());
                }
            }
        }
    }
    else {
        for(const auto& cell : table.cells) {
            const auto trLbl = i18n::trDynamic(cell.first.view(), zh);
            pushItem(trLbl.view(), cell.second.view(), textSecondary());
        }
    }

    const int availW = std::max(260, usableRight - 16);
    const int cols = std::max(1, std::min<int>(4, availW / 245));
    const int cellW = availW / cols;
    const int rows = (itemCount > static_cast<std::size_t>(cols)) ? 2 : 1;
    const int rowH = rows == 2 ? 28 : 44;
    for(std::size_t idx = 0; idx < itemCount && idx < static_cast<std::size_t>(cols * 2); ++idx) {
        const int col = static_cast<int>(idx) % cols;
        const int row = static_cast<int>(idx) / cols;
        const int x = 16 + col * cellW;
        const int y = bodyTop + (rows == 1 ? 10 : (row * rowH + 2));
        const auto& cell = items[idx];
        const int labelW = std::min(108, cellW * 44 / 100);
        const int valW = std::max(60, cellW - labelW - 18);
        const bool invalid = cell.value == "---";
        drawText(layer, cell.label.view(), x, y, labelW, font(FontSize::Tiny, true), cell.labelColor);
        drawText(layer, cell.value.view(), x + labelW, y, valW, font(FontSize::Tiny, true),
                 invalid ? textDisabled() : textPrimary(), LV_TEXT_ALIGN_RIGHT);
        if(col + 1 < cols) {
            drawLine(layer, x + cellW - 8, y + 2, x + cellW - 8, y + 18, deepSlate(), 1);
        }
    }
}

} // namespace freescope
