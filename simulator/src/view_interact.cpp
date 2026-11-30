#include "scope_view.hpp"

#include <algorithm>
#include <cmath>

namespace freescope {
using namespace ui;

namespace {

constexpr int kSeamGrab = 12;
constexpr int kMoveThreshold = 12;

double clampFraction(double value, double low, double high)
{
    return std::clamp(value, low, high);
}

} // namespace

void ScopeView::diagramInput(lv_event_t* event)
{
    auto* view = static_cast<ScopeView*>(lv_event_get_user_data(event));
    view->onDiagramInput(lv_event_get_code(event), pointerOf(event));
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

void ScopeView::onDiagramInput(lv_event_code_t code, const lv_point_t& p)
{
    const DiagramGeometry g = computeGeometry();
    const lv_area_t& b = g.bounds;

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
                    refresh();
                    return;
                }
                if(p.x < kResultTab1W + kResultTab2W) {
                    statisticsTab_ = true;
                    refresh();
                    return;
                }
            }
        }
        if(HitRegion* hit = hitAt(diagramHits_, p)) {
            drag_ = DragNone;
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
        drag_ = DragPan;
        if(g.count >= 2 && std::abs(p.x - g.splitX) <= kSeamGrab) {
            drag_ = DragSplitX;
        }
        else if(g.count >= 3 && std::abs(p.y - g.splitY) <= kSeamGrab &&
                (p.x < g.splitX || g.count >= 4)) {
            drag_ = DragSplitY;
        }
        else if(model_.zoomState().active) {
            drag_ = DragZoom;
        }
        else if(model_.cursorsEnabled()) {
            const int slot = std::max(0, paneAt(g, p));
            const lv_area_t& a = g.areas[static_cast<std::size_t>(slot)];
            const double x1 = a.x1 + model_.cursorOneFraction() * (a.x2 - a.x1);
            const double x2 = a.x1 + model_.cursorTwoFraction() * (a.x2 - a.x1);
            if(std::abs(p.x - x1) <= 16 || std::abs(p.x - x2) <= 16) {
                drag_ = DragCursor;
                dragChannel_ = std::abs(p.x - x1) <= std::abs(p.x - x2) ? 0 : 1;
            }
        }
        dragOrigin_ = model_.horizontalPositionDivisions();
        dragOriginV_ = model_.selectedChannel().offsetDivisions;
        refresh();
        return;
    }

    if(code == LV_EVENT_PRESSING) {
        dragNow_ = p;
        const int dx = p.x - dragStart_.x;
        const int dy = p.y - dragStart_.y;
        const int slot = std::max(0, paneAt(g, dragStart_));
        const lv_area_t& a = g.areas[static_cast<std::size_t>(slot)];
        const double w = std::max(1, a.x2 - a.x1);
        const double h = std::max(1, a.y2 - a.y1);
        switch(drag_) {
            case DragSplitX:
                verticalSplit_ = clampFraction((p.x - b.x1) / static_cast<double>(b.x2 - b.x1), 0.25, 0.75);
                break;
            case DragSplitY:
                horizontalSplit_ = clampFraction((p.y - b.y1) / static_cast<double>(b.y2 - b.y1), 0.25, 0.75);
                break;
            case DragZoom:
                model_.setZoomWindow(clampFraction((p.x - a.x1) / w, 0.0, 1.0),
                                     model_.zoomState().widthFraction);
                break;
            case DragCursor:
                model_.setCursorFraction(dragChannel_, clampFraction((p.x - a.x1) / w, 0.02, 0.98));
                break;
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
                        const auto& ch = model_.channels()[std::min(model_.triggerSource(), kChannelCount - 1)];
                        const double div = ((a.y1 + h / 2.0) - p.y) / (h / 10.0);
                        model_.setTriggerLevelVolts((div - ch.offsetDivisions) * ch.voltsPerDivision - ch.offsetVolts);
                    }
                    else {
                        model_.setChannelOffsetDivisions(model_.selectedChannelIndex(),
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

    if(code == LV_EVENT_RELEASED && drag_ == DragPan && !dragMoved_) {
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
