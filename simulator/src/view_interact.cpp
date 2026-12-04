#include "scope_view.hpp"

#include <algorithm>
#include <cmath>

namespace freescope {
using namespace ui;

namespace {

constexpr int kSeamGrab = 22;
constexpr int kMoveThreshold = 12;

double clampFraction(double value, double low, double high)
{
    return std::clamp(value, low, high);
}

} // namespace

void ScopeView::diagramInput(lv_event_t* event)
{
    auto* view = static_cast<ScopeView*>(lv_event_get_user_data(event));
    const lv_event_code_t code = lv_event_get_code(event);
    if(code == LV_EVENT_KEY) {
        const std::uint32_t key = lv_event_get_key(event);
        if(view->keyboardOpen_) {
            view->onKeyboardInput(code, pointerOf(event), key);
        }
        else if(key == LV_KEY_ESC) {
            if(view->openDropdownTile_ >= 0) {
                view->openDropdownTile_ = -1;
                lv_obj_invalidate(view->dialog_);
            }
            else if(view->hostPanelOpen_) {
                view->hostPanelOpen_ = false;
                lv_obj_invalidate(view->diagram_);
            }
            else if(view->infoOpen_) {
                view->infoOpen_ = false;
                lv_obj_invalidate(view->diagram_);
            }
            else if(view->model_.menuOpen()) {
                view->model_.dispatch(UiAction::CloseMenu);
            }
            view->refresh();
        }
        else {
            /* P1-6: PC keyboard shortcuts when virtual keyboard is closed. */
            if(key == ' ') {
                view->model_.dispatch(UiAction::RunStop);
            }
            else if(key == 'a' || key == 'A') {
                view->model_.dispatch(UiAction::AutoSetup);
            }
            else if(key == 's' || key == 'S') {
                view->model_.dispatch(UiAction::Single);
            }
            else if(key == 'm' || key == 'M') {
                view->model_.dispatch(UiAction::ToggleMenu);
            }
            else if(key == 'z' || key == 'Z') {
                view->model_.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::Zoom));
            }
            else if(key == 'c' || key == 'C') {
                view->model_.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::AddCursor));
            }
            else if(key == 'f' || key == 'F') {
                view->model_.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::AddSpectrum));
            }
            else if(key == 0x1A) { /* Ctrl+Z */
                view->model_.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::Undo));
            }
            else if(key == 0x19) { /* Ctrl+Y */
                view->model_.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::Redo));
            }
            else if(key == LV_KEY_DEL) {
                view->model_.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::Delete));
            }
            else if(key == '0') {
                view->model_.setChannelOffsetDivisions(view->model_.selectedChannelIndex(), 0.0);
                view->model_.setHorizontalPositionDivisions(0.0);
                view->model_.showInfoToast("Offset & H-Pos centered");
            }
            else if(key == '?') {
                view->model_.showInfoToast("Keys: Space=Run A=Auto S=Single M=Menu Z=Zoom C=Cur F=FFT 0=Zero Ctrl+Z/Y");
            }
            else if(key >= '1' && key <= '4') {
                view->model_.dispatch(UiAction::SelectChannel, static_cast<int>(key - '1'));
            }
            else if(key == LV_KEY_LEFT) {
                view->model_.stepTimebasePublic(-1);
            }
            else if(key == LV_KEY_RIGHT) {
                view->model_.stepTimebasePublic(1);
            }
            else if(key == LV_KEY_UP) {
                view->model_.stepChannelScale(-1);
            }
            else if(key == LV_KEY_DOWN) {
                view->model_.stepChannelScale(1);
            }
            view->refresh();
        }
    }
    else {
        view->onDiagramInput(code, pointerOf(event));
    }
}

int ScopeView::paneAt(const DiagramGeometry& g, const lv_point_t& p) const
{
    for(int slot = 0; slot < g.count; ++slot) {
        const lv_area_t& a = g.areas[static_cast<std::size_t>(slot)];
        if(p.x >= a.x1 && p.x <= a.x2 && p.y >= a.y1 && p.y <= a.y2) {
            return slot;
        }
    }
    return -1;
}

bool ScopeView::selectPaneAtScreenPoint(int screenX, int screenY)
{
    if(model_.isUnifiedTimebaseMode()) {
        return false;
    }
    const DiagramGeometry g = computeGeometry();
    const lv_point_t p{unpx(screenX), unpx(screenY)};
    const int slot = paneAt(g, p);
    if(slot < 0) {
        return false;
    }
    const std::uint32_t mask = g.masks[static_cast<std::size_t>(slot)];
    if((mask & (1U << model_.selectedChannelIndex())) != 0U) {
        return true;
    }
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        if((mask & (1U << ch)) != 0U) {
            model_.dispatch(UiAction::SelectChannel, static_cast<int>(ch));
            return true;
        }
    }
    if((mask & (1U << kChannelCount)) != 0U) {
        model_.dispatch(UiAction::SelectChannel, static_cast<int>(model_.mathSourceA()));
        return true;
    }
    return false;
}

int ScopeView::selectedPaneSlot(const DiagramGeometry& g) const
{
    for(int slot = 0; slot < g.count; ++slot) {
        if((g.masks[static_cast<std::size_t>(slot)] & (1U << model_.selectedChannelIndex())) != 0U) {
            return slot;
        }
    }
    return 0;
}

void ScopeView::onDiagramInput(lv_event_code_t code, const lv_point_t& p)
{
    const DiagramGeometry g = computeGeometry();
    const lv_area_t& b = g.bounds;

    if(code == LV_EVENT_RELEASED) {
        HitRegion* overlay = hitAt(diagramHits_, p);
        if(overlay != nullptr && overlay->kind == HitInfoClear) {
            model_.clearNotifications();
            lv_obj_invalidate(diagram_);
            refresh();
            return;
        }
        if(overlay != nullptr && (overlay->kind == HitInfoPanel || overlay->kind == HitToast)) return;
    }

    if(code == LV_EVENT_PRESSED) {
        dragStart_ = dragNow_ = p;
        dragMoved_ = false;
        dragAxis_ = 0;
        /* Result-table tab strip: switch Measure / Statistics sheets. */
        if(model_.resultTable().visible) {
            const int stripTop = kDiagramY + kDiagramH - kResultTableH;
            if(p.y >= stripTop && p.y < stripTop + kResultTabH) {
                if(p.x < kResultTab1W) {
                    statisticsTab_ = false;
                    lv_obj_invalidate(diagram_);
                    refresh();
                    return;
                }
                if(p.x < kResultTab1W + kResultTab2W) {
                    statisticsTab_ = true;
                    lv_obj_invalidate(diagram_);
                    refresh();
                    return;
                }
            }
        }
        if(HitRegion* hit = hitAt(diagramHits_, p)) {
            if(hit->kind == HitInfoPanel || hit->kind == HitInfoClear || hit->kind == HitToast) {
                drag_ = DragNone;
                return;
            }
            drag_ = DragNone;
            if(hit->kind == HitHostToggle) {
                hostPanelOpen_ = !hostPanelOpen_;
                if(hostPanelOpen_) {
                    infoOpen_ = false;
                    if(model_.menuOpen()) model_.dispatch(UiAction::CloseMenu);
                }
                lv_obj_invalidate(diagram_);
                refresh();
                return;
            }
            if(hit->kind == HitHostPanelClose) {
                hostPanelOpen_ = false;
                lv_obj_invalidate(diagram_);
                refresh();
                return;
            }
            if(hit->kind == HitHostPanel) {
                return;
            }
            if(hit->kind == HitHostMode) {
                if(hostActionHandler_ != nullptr) {
                    const HostUiEvent ev = hit->a == 0 ? HostUiEvent::SelectModeSim
                                                       : (hit->a == 1 ? HostUiEvent::SelectModeMock
                                                                      : (hit->a == 2 ? HostUiEvent::SelectModeTcp
                                                                                     : HostUiEvent::SelectModeUsb3));
                    hostActionHandler_(ev, nullptr, hostActionContext_);
                }
                lv_obj_invalidate(diagram_);
                refresh();
                return;
            }
            if(hit->kind == HitHostIpEdit) {
                openHostIpKeyboard();
                refresh();
                return;
            }
            if(hit->kind == HitHostIpPreset) {
                const char* preset = hit->a == 0 ? "192.168.2.1" : "127.0.0.1";
                if(hostActionHandler_ != nullptr) {
                    hostActionHandler_(HostUiEvent::SetHostIp, preset, hostActionContext_);
                }
                lv_obj_invalidate(diagram_);
                refresh();
                return;
            }
            if(hit->kind == HitHostUsb3Preset) {
                const char* target = hit->a == 0 ? "virtual://ch32-v3" : "usb3://ch32";
                if(hostActionHandler_ != nullptr) {
                    hostActionHandler_(HostUiEvent::SetUsb3Target, target, hostActionContext_);
                }
                lv_obj_invalidate(diagram_);
                refresh();
                return;
            }
            if(hit->kind == HitHostUsb3Export) {
                if(hostActionHandler_ != nullptr && hostBadge_.usb3CanExport && !hostBadge_.usb3Exporting) {
                    hostActionHandler_(HostUiEvent::Usb3Export10M, nullptr, hostActionContext_);
                }
                lv_obj_invalidate(diagram_);
                refresh();
                return;
            }
            if(hit->kind == HitHostUsb3Unplug) {
                if(hostActionHandler_ != nullptr && hostBadge_.usb3CanSimulateUnplug) {
                    hostActionHandler_(HostUiEvent::Usb3SimulateUnplug, nullptr, hostActionContext_);
                }
                lv_obj_invalidate(diagram_);
                refresh();
                return;
            }
            if(hit->kind == HitHostReconnect) {
                if(hostActionHandler_ != nullptr) {
                    hostActionHandler_(HostUiEvent::Reconnect, nullptr, hostActionContext_);
                }
                lv_obj_invalidate(diagram_);
                refresh();
                return;
            }
            if(hit->kind == HitHostFallbackSim) {
                if(hostActionHandler_ != nullptr) {
                    hostActionHandler_(HostUiEvent::SelectModeSim, nullptr, hostActionContext_);
                }
                lv_obj_invalidate(diagram_);
                refresh();
                return;
            }
            if(hit->kind == HitStatsPrev) {
                if(statsPage_ > 0) --statsPage_;
                lv_obj_invalidate(diagram_);
                refresh();
                return;
            }
            if(hit->kind == HitBusPrev || hit->kind == HitBusNext) {
                const auto page = model_.busEventPage();
                if(hit->kind == HitBusNext) model_.setBusEventPage(page + 1u);
                else if(page > 0u) model_.setBusEventPage(page - 1u);
                refresh();
                return;
            }
            if(hit->kind == HitBusTable || hit->kind == HitOverlayPassive) return;
            if(hit->kind == HitChannelLabel) {
                drag_ = DragChannelLabel;
                dragChannel_ = hit->a;
                dragLabelSlot_ = hit->b;
                dragLabelOffX_ = p.x - (hit->area.x1 + hit->area.x2) / 2;
                dragLabelOffY_ = p.y - (hit->area.y1 + hit->area.y2) / 2;
                dragMoved_ = false;
                return;
            }
            if(hit->kind == HitStatsNext) {
                const int maxPage = std::max(0, static_cast<int>((model_.measurementResults().size() + 1U) / 2U) - 1);
                if(statsPage_ < maxPage) ++statsPage_;
                lv_obj_invalidate(diagram_);
                refresh();
                return;
            }
            if(hit->kind == HitHostRecord) {
                if(hostActionHandler_ != nullptr) {
                    hostActionHandler_(HostUiEvent::ToggleRecord, nullptr, hostActionContext_);
                }
                lv_obj_invalidate(diagram_);
                refresh();
                return;
            }
            if(hit->kind == 1) {
                model_.dispatch(UiAction::SelectDiagramSet, hit->a);
            }
            else if(hit->kind == 2) {
                model_.dispatch(UiAction::CloseDiagramSet, hit->a);
            }
            else {
                model_.dispatch(UiAction::AddDiagramSet);
            }
            refresh();
            return;
        }
        if(hostPanelOpen_) {
            hostPanelOpen_ = false;
            drag_ = DragNone;
            lv_obj_invalidate(diagram_);
            refresh();
            return;
        }
        drag_ = DragPan;
        const int zoomSlot = selectedPaneSlot(g);
        const int hitSlot = paneAt(g, p);
        dragChannel_ = -1;
        if(hitSlot >= 0) {
            const std::uint32_t m = g.masks[static_cast<std::size_t>(hitSlot)];
            if((m & (1U << model_.selectedChannelIndex())) != 0U) {
                dragChannel_ = static_cast<int>(model_.selectedChannelIndex());
            }
            else {
                for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
                    if((m & (1U << ch)) != 0U) {
                        dragChannel_ = static_cast<int>(ch);
                        break;
                    }
                }
            }
        }
        int zoomPaneTop = 0;
        const bool inZoomPane = hitSlot == zoomSlot;
        if(model_.zoomState().active && inZoomPane) {
            const lv_area_t& primary = g.areas[static_cast<std::size_t>(zoomSlot)];
            const int paneHeight = (primary.y2 - primary.y1) * 30 / 100;
            zoomPaneTop = primary.y2 - paneHeight;
            if(p.y >= zoomPaneTop) {
                /* Allow dragging X1/X2 cursors inside the zoomed inset before panning the zoom window. */
                bool grabbedZoomCursor = false;
                if(model_.cursorsEnabled()) {
                    const ZoomState& zoom = model_.zoomState();
                    const double z0 = clampFraction(zoom.centerFraction - zoom.widthFraction * 0.5, 0.0, 1.0);
                    const double z1 = clampFraction(zoom.centerFraction + zoom.widthFraction * 0.5, 0.0, 1.0);
                    const double w = static_cast<double>(primary.x2 - primary.x1);
                    if(z1 > z0) {
                        const double zx1 = primary.x1 + ((model_.cursorOneFraction() - z0) / (z1 - z0)) * w;
                        const double zx2 = primary.x1 + ((model_.cursorTwoFraction() - z0) / (z1 - z0)) * w;
                        if(std::abs(p.x - zx1) <= 22.0 || std::abs(p.x - zx2) <= 22.0) {
                            drag_ = DragCursor;
                            dragChannel_ = std::abs(p.x - zx1) <= std::abs(p.x - zx2) ? 0 : 1;
                            grabbedZoomCursor = true;
                        }
                    }
                }
                if(!grabbedZoomCursor) {
                    drag_ = DragZoomPane;
                }
            }
            else {
                const ZoomState& zoom = model_.zoomState();
                const double width = static_cast<double>(primary.x2 - primary.x1);
                const double centerX = primary.x1 + zoom.centerFraction * width;
                const double halfWidth = zoom.widthFraction * width * 0.5;
                const double leftEdge = centerX - halfWidth;
                const double rightEdge = centerX + halfWidth;
                if(std::abs(p.x - leftEdge) <= 22) drag_ = DragZoomLeft;
                else if(std::abs(p.x - rightEdge) <= 22) drag_ = DragZoomRight;
                else if(p.x >= leftEdge && p.x <= rightEdge) drag_ = DragZoomCenter;
            }
        }
        if(drag_ == DragZoomPane || drag_ == DragZoomLeft || drag_ == DragZoomRight ||
           drag_ == DragZoomCenter) {
            dragZoomCenter_ = model_.zoomState().centerFraction;
            dragZoomWidth_ = model_.zoomState().widthFraction;
        }
        else if(g.count >= 2 && std::abs(p.x - g.splitX) <= kSeamGrab) {
            drag_ = DragSplitX;
        }
        else if(g.count >= 3 && std::abs(p.y - g.splitY) <= kSeamGrab &&
                (p.x < g.splitX || g.count >= 4)) {
            drag_ = DragSplitY;
        }
        else {
            const int slot = paneAt(g, p);
            if(slot >= 0) {
                const lv_area_t& a = g.areas[static_cast<std::size_t>(slot)];
                const std::uint32_t mask = g.masks[static_cast<std::size_t>(slot)];
                const double paneH = std::max(1.0, static_cast<double>(a.y2 - a.y1));
                const std::size_t trigCh = std::min(model_.triggerSource(), kChannelCount - 1);
                /* P1-2: Direct drag of right-edge T flag (or trigger line near right edge). */
                if((mask & (1U << trigCh)) != 0U) {
                    const double trigDiv = model_.displayDivisions(trigCh, model_.triggerLevelVolts());
                    const double trigY = std::clamp(
                        (a.y1 + paneH * 0.5) - trigDiv * (paneH * 0.1),
                        static_cast<double>(a.y1 + 14), static_cast<double>(a.y2 - 14));
                    if(p.x >= a.x2 - 64 && std::abs(p.y - trigY) <= 22.0) {
                        drag_ = DragTriggerLevel;
                    }
                }
                /* P1-2: Direct drag of X1/X2 and Y1/Y2 cursors (only on the active cursor pane). */
                int cursorPane = 0;
                for(int s = 0; s < g.count; ++s) {
                    if((g.masks[static_cast<std::size_t>(s)] & (1U << model_.selectedChannelIndex())) != 0U) {
                        cursorPane = s;
                        break;
                    }
                }
                if(drag_ == DragPan && model_.cursorsEnabled() && slot == cursorPane) {
                    const double x1 = a.x1 + model_.cursorOneFraction() * (a.x2 - a.x1);
                    const double x2 = a.x1 + model_.cursorTwoFraction() * (a.x2 - a.x1);
                    if(std::abs(p.x - x1) <= 22.0 || std::abs(p.x - x2) <= 22.0) {
                        drag_ = DragCursor;
                        dragChannel_ = std::abs(p.x - x1) <= std::abs(p.x - x2) ? 0 : 1;
                    }
                    else if(!model_.cursorTracksWaveform()) {
                        const std::size_t refCh = model_.selectedChannelIndex();
                        const double y1 = std::clamp(
                            (a.y1 + paneH * 0.5) - model_.displayDivisions(refCh, model_.cursorYVolts(0)) * (paneH * 0.1),
                            static_cast<double>(a.y1 + 14), static_cast<double>(a.y2 - 28));
                        const double y2 = std::clamp(
                            (a.y1 + paneH * 0.5) - model_.displayDivisions(refCh, model_.cursorYVolts(1)) * (paneH * 0.1),
                            static_cast<double>(a.y1 + 14), static_cast<double>(a.y2 - 28));
                        if(std::abs(p.y - y1) <= 22.0 || std::abs(p.y - y2) <= 22.0) {
                            drag_ = DragCursorY;
                            dragChannel_ = std::abs(p.y - y1) <= std::abs(p.y - y2) ? 0 : 1;
                        }
                    }
                }
            }
        }
        dragOrigin_ = model_.horizontalPositionDivisions();
        dragOriginV_ = (dragChannel_ >= 0 && static_cast<std::size_t>(dragChannel_) < kChannelCount)
                           ? model_.channels()[static_cast<std::size_t>(dragChannel_)].offsetDivisions
                           : 0.0;
        refresh();
        return;
    }

    if(code == LV_EVENT_PRESSING) {
        dragNow_ = p;
        const int dx = p.x - dragStart_.x;
        const int dy = p.y - dragStart_.y;
        const int slot = std::max(0, paneAt(g, dragStart_));
        const lv_area_t& a = g.areas[static_cast<std::size_t>(slot)];
        const double w = std::max(1, static_cast<int>(a.x2 - a.x1));
        const double h = std::max(1, static_cast<int>(a.y2 - a.y1));
        switch(drag_) {
            case DragSplitX:
                verticalSplit_ = clampFraction((p.x - b.x1) / static_cast<double>(b.x2 - b.x1), 0.25, 0.75);
                break;
            case DragSplitY:
                horizontalSplit_ = clampFraction((p.y - b.y1) / static_cast<double>(b.y2 - b.y1), 0.25, 0.75);
                break;
            case DragZoomCenter:
                dragMoved_ = std::hypot(dx, dy) > kMoveThreshold;
                if(dragMoved_) {
                    model_.setZoomWindow(dragZoomCenter_ + dx / w, dragZoomWidth_);
                }
                break;
            case DragZoomLeft: {
                dragMoved_ = std::hypot(dx, dy) > kMoveThreshold;
                if(dragMoved_) {
                    model_.setZoomWindow(dragZoomCenter_ + dx / (2.0 * w), dragZoomWidth_ - dx / w);
                }
                break;
            }
            case DragZoomRight:
                dragMoved_ = std::hypot(dx, dy) > kMoveThreshold;
                if(dragMoved_) {
                    model_.setZoomWindow(dragZoomCenter_ + dx / (2.0 * w), dragZoomWidth_ + dx / w);
                }
                break;
            case DragZoomPane: {
                dragMoved_ = std::hypot(dx, dy) > kMoveThreshold;
                if(dragMoved_) {
                    model_.setZoomWindow(dragZoomCenter_ + dx / w * dragZoomWidth_, dragZoomWidth_);
                }
                break;
            }
            case DragCursor: {
                double frac = clampFraction((p.x - a.x1) / w, 0.0, 1.0);
                const int zTop = a.y2 - (a.y2 - a.y1) * 30 / 100;
                if(slot == selectedPaneSlot(g) && model_.zoomState().active && dragStart_.y >= zTop) {
                    const ZoomState& z = model_.zoomState();
                    const double z0 = clampFraction(z.centerFraction - z.widthFraction * 0.5, 0.0, 1.0);
                    const double z1 = clampFraction(z.centerFraction + z.widthFraction * 0.5, 0.0, 1.0);
                    frac = z0 + frac * (z1 - z0);
                }
                model_.setCursorFraction(dragChannel_, clampFraction(frac, 0.02, 0.98));
                break;
            }
            case DragCursorY: {
                static constexpr double kProbeMult[4] = {1.0, 10.0, 100.0, 1000.0};
                const auto& ch = model_.channels()[model_.selectedChannelIndex()];
                const double probe = kProbeMult[std::clamp(ch.probeRatioIndex, 0, 3)];
                const double sign = ch.invert ? -1.0 : 1.0;
                const double div = ((a.y1 + h * 0.5) - p.y) / (h * 0.1);
                model_.setCursorYVolts(dragChannel_, ((div - ch.offsetDivisions) * ch.voltsPerDivision * sign - ch.offsetVolts) * probe);
                break;
            }
            case DragTriggerLevel: {
                static constexpr double kProbeMult[4] = {1.0, 10.0, 100.0, 1000.0};
                const auto& ch = model_.channels()[std::min(model_.triggerSource(), kChannelCount - 1)];
                const double probe = kProbeMult[std::clamp(ch.probeRatioIndex, 0, 3)];
                const double sign = ch.invert ? -1.0 : 1.0;
                const double div = ((a.y1 + h * 0.5) - p.y) / (h * 0.1);
                model_.setTriggerLevelVolts(((div - ch.offsetDivisions) * ch.voltsPerDivision * sign - ch.offsetVolts) * probe);
                break;
            }
            case DragChannelLabel: {
                if(dragChannel_ >= 0 && static_cast<std::size_t>(dragChannel_) < kChannelCount &&
                   dragLabelSlot_ >= 0 && dragLabelSlot_ < g.count) {
                    if(std::hypot(dx, dy) > 4) dragMoved_ = true;
                    if(dragMoved_) {
                        const lv_area_t& la = g.areas[static_cast<std::size_t>(dragLabelSlot_)];
                        const double lw = std::max(1.0, static_cast<double>(la.x2 - la.x1));
                        const double lh = std::max(1.0, static_cast<double>(la.y2 - la.y1));
                        const double fx = clampFraction((p.x - dragLabelOffX_ - la.x1) / lw, 0.06, 0.94);
                        const double fy = clampFraction((p.y - dragLabelOffY_ - la.y1) / lh, 0.06, 0.90);
                        model_.setChannelLabelPos(static_cast<std::size_t>(dragChannel_),
                                                  static_cast<std::uint16_t>(std::lround(fx * 1000.0)),
                                                  static_cast<std::uint16_t>(std::lround(fy * 1000.0)));
                        lv_obj_invalidate(diagram_);
                    }
                }
                break;
            }
            case DragPan:
                if(!dragMoved_ && std::hypot(dx, dy) > kMoveThreshold) {
                    dragMoved_ = true;
                    dragAxis_ = std::abs(dx) >= std::abs(dy) ? 0 : 1;
                }
                if(dragMoved_ && dragAxis_ == 0) {
                    model_.setHorizontalPositionDivisions(dragOrigin_ - dx / w * 10.0);
                }
                else if(dragMoved_) {
                    if(model_.menuOpen() && model_.page() == MenuPage::Trigger) {
                        static constexpr double kProbeMult[4] = {1.0, 10.0, 100.0, 1000.0};
                        const auto& ch = model_.channels()[std::min(model_.triggerSource(), kChannelCount - 1)];
                        const double probe = kProbeMult[std::clamp(ch.probeRatioIndex, 0, 3)];
                        const double sign = ch.invert ? -1.0 : 1.0;
                        const double div = ((a.y1 + h / 2.0) - p.y) / (h / 10.0);
                        model_.setTriggerLevelVolts(((div - ch.offsetDivisions) * ch.voltsPerDivision * sign - ch.offsetVolts) * probe);
                    }
                    else if(dragChannel_ >= 0 && static_cast<std::size_t>(dragChannel_) < kChannelCount) {
                        model_.setChannelOffsetDivisions(static_cast<std::size_t>(dragChannel_),
                                                         dragOriginV_ - dy / h * 10.0);
                    }
                }
                break;
            default:
                break;
        }
        refresh();
        return;
    }

    if(code == LV_EVENT_RELEASED && drag_ == DragZoomCenter && !dragMoved_) {
        const int slot = std::max(0, paneAt(g, dragStart_));
        const lv_area_t& area = g.areas[static_cast<std::size_t>(slot)];
        const double width = std::max(1, static_cast<int>(area.x2 - area.x1));
        model_.setZoomWindow((p.x - area.x1) / width, dragZoomWidth_);
    }
    else if(code == LV_EVENT_RELEASED && drag_ == DragZoomPane && !dragMoved_) {
        const int slot = std::max(0, paneAt(g, dragStart_));
        const lv_area_t& area = g.areas[static_cast<std::size_t>(slot)];
        const double width = std::max(1, static_cast<int>(area.x2 - area.x1));
        const double fraction = clampFraction((p.x - area.x1) / width, 0.0, 1.0);
        model_.setZoomWindow(dragZoomCenter_ + (fraction - 0.5) * dragZoomWidth_, dragZoomWidth_);
    }
    else if(code == LV_EVENT_RELEASED && drag_ == DragChannelLabel && !dragMoved_) {
        if(dragChannel_ >= 0 && static_cast<std::size_t>(dragChannel_) < kChannelCount) {
            model_.dispatch(UiAction::SelectChannel, dragChannel_);
        }
    }
    else if(code == LV_EVENT_RELEASED && drag_ == DragPan && !dragMoved_) {
        const int slot = paneAt(g, p);
        if(slot >= 0) {
            const std::uint32_t mask = g.masks[static_cast<std::size_t>(slot)];
            for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
                if((mask & (1U << ch)) != 0U) {
                    model_.dispatch(UiAction::SelectChannel, static_cast<int>(ch));
                    break;
                }
            }
        }
    }
    drag_ = DragNone;
    refresh();
}

void ScopeView::knobTurn(int steps)
{
    model_.knobTurn(steps);
    refresh();
}

} // namespace freescope
