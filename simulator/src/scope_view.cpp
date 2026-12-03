#include "scope_view.hpp"

#include <algorithm>

#include "ui_draw.hpp"

namespace freescope {
using namespace ui;

namespace {


lv_point_t currentPointer(lv_event_t* event)
{
    lv_point_t point{0, 0};
    lv_indev_t* indev = lv_event_get_indev(event);
    if(indev != nullptr) {
        lv_indev_get_point(indev, &point);
    }
    return {unpx(point.x), unpx(point.y)};
}

} // namespace

ScopeView::ScopeView(ScopeModel& model, lv_group_t* inputGroup, std::uint32_t (*busClockMs)())
    : model_(model), inputGroup_(inputGroup), busClockMs_(busClockMs)
{
}

lv_area_t ScopeView::busTableArea() const
{
    const int bottom = kSignalBarY - 1 - (model_.resultTableVisible() ? kResultTableH : 0);
    return {0, bottom - kBusTableH + 1, kScreenW - 1, bottom};
}

lv_area_t ScopeView::busRibbonArea(const DiagramGeometry& geometry) const
{
    // Keep waveform clipping stable as decoded events appear and disappear.
    if(model_.busConfig().enabled) {
        const auto bit = 1u << model_.busConfig().sources[0];
        for(int pane = 0; pane < geometry.count; ++pane) {
            const auto slot = static_cast<std::size_t>(pane);
            if((geometry.masks[slot] & bit) == 0) continue;
            const auto& area = geometry.areas[slot];
            return {area.x1, area.y1 + kTabH + 8, area.x2, area.y1 + kTabH + 34};
        }
    }
    return {0, 0, -1, -1};
}

template<void (ScopeView::*Draw)(lv_layer_t*)>
void ScopeView::drawSurface(lv_event_t* event)
{
    auto* view = static_cast<ScopeView*>(lv_event_get_user_data(event));
    auto* object = lv_event_get_target_obj(event);
    if(lv_obj_has_flag(object, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS)) {
        measuredDrawObject = object;
    }
    (view->*Draw)(lv_event_get_layer(event));
    measuredDrawObject = nullptr;
}

void ScopeView::countDrawTasks(std::uint64_t& counter)
{
    for(auto* object : {lv_screen_active(), diagram_, toolbar_, status_, signalBar_, nav_, dialog_}) {
        lv_obj_add_flag(object, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
        lv_obj_add_event_cb(object, [](lv_event_t* event) {
            ++*static_cast<std::uint64_t*>(lv_event_get_user_data(event));
        }, LV_EVENT_DRAW_TASK_ADDED, &counter);
    }
}

lv_obj_t* ScopeView::createSurface(int x, int y, int w, int h, lv_event_cb_t draw,
                                   lv_event_cb_t input)
{
    lv_obj_t* object = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(object);
    lv_obj_set_pos(object, px(x), px(y));
    lv_obj_set_size(object, px(x + w) - px(x), px(y + h) - px(y));
    lv_obj_clear_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(object, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    if(input != nullptr) {
        lv_obj_add_flag(object, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(object, input, LV_EVENT_PRESSED, this);
        lv_obj_add_event_cb(object, input, LV_EVENT_PRESSING, this);
        lv_obj_add_event_cb(object, input, LV_EVENT_RELEASED, this);
        lv_obj_add_event_cb(object, input, LV_EVENT_PRESS_LOST, this);
    }
    lv_obj_add_event_cb(object, draw, LV_EVENT_DRAW_MAIN, this);
    return object;
}

void ScopeView::build()
{
    toolbarHits_.reserve(16);
    diagramHits_.reserve(kDiagramSetCapacity * 4 + kNotificationCapacity * 2 + 11);
    signalHits_.reserve(kTraceCount + kChannelCount + kActivatorCapacity + 1);
    navHits_.reserve(kNavItemCapacity + 2);
    dialogHits_.reserve(kDialogTileCapacity * 3 + kDialogSectionCapacity +
                        kChannelCount + 1);
    if(!directWaveformMode_) {
        tracePixels_.resize(static_cast<std::size_t>(px(kScreenW)) *
                            (px(kSignalBarY) - px(kDiagramY)));
    }
    lv_obj_t* screen = lv_screen_active();
    lv_obj_set_style_bg_color(screen, hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_pad_all(screen, 0, LV_PART_MAIN);
    lv_obj_set_style_border_width(screen, 0, LV_PART_MAIN);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    diagram_ = createSurface(0, kDiagramY, kScreenW, kDiagramH, drawSurface<&ScopeView::drawDiagrams>, diagramInput);
    lv_obj_add_event_cb(diagram_, diagramInput, LV_EVENT_KEY, this);
    toolbar_ = createSurface(0, 0, kStatusX, kToolbarH, drawSurface<&ScopeView::drawToolbar>, toolbarInput);
    status_ = createSurface(kStatusX, 0, kScreenW - kStatusX, kToolbarH,
                            drawSurface<&ScopeView::drawStatus>, statusInput);
    signalBar_ = createSurface(0, kSignalBarY, kScreenW, kSignalBarH, drawSurface<&ScopeView::drawSignalBar>, signalInput);
    nav_ = createSurface(kNavArea.x1, kMenuTop, kNavW, kSignalBarY - kMenuTop,
                         drawSurface<&ScopeView::drawNav>, navInput);
    dialog_ = createSurface(kDialogArea.x1, kMenuTop, kDialogW,
                            kSignalBarY - kMenuTop, drawSurface<&ScopeView::drawDialog>, dialogInput);
    keyboard_ = createSurface(0, kDiagramY, kScreenW, kDiagramH,
                              drawSurface<&ScopeView::drawKeyboard>, keyboardInput);
    lv_obj_add_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(keyboard_, keyboardInput, LV_EVENT_KEY, this);
    if(inputGroup_ != nullptr) {
        lv_group_add_obj(inputGroup_, diagram_);
        lv_group_add_obj(inputGroup_, keyboard_);
    }

    clockTick_ = lv_tick_get();
    syncMenuVisibility();
    lv_timer_create(refreshTimer, 33, this);
}

bool ScopeView::syncMenuVisibility()
{
    const bool open = model_.menuOpen();
    if(open == !lv_obj_has_flag(nav_, LV_OBJ_FLAG_HIDDEN)) {
        return false;
    }
    for(lv_obj_t* object : {nav_, dialog_}) {
        if(open) {
            lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
        }
        else {
            lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if(open && hostPanelOpen_) {
        hostPanelOpen_ = false;
        lv_obj_invalidate(diagram_);
    }
    if(!open) {
        openDropdownTile_ = -1;
    }
    if(!open && keyboardOpen_ && keyboardTileIndex_ >= 0) {
        keyboardOpen_ = false;
        keyboardTileIndex_ = -1;
        lv_obj_add_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);
    }
    return true;
}

void ScopeView::refresh()
{
    const auto revision = model_.revision();
    const auto busDataRevision = model_.busDataRevision();
    const auto waveform = model_.waveformRevision();
    const auto statusHeaderRevision = model_.statusHeaderRevision();
    const bool stateChanged = revision != revision_;
    const bool busDataChanged = busDataRevision != busDataRevision_ && model_.busConfig().enabled;
    const bool waveformChanged = waveform != waveformRevision_;
    const bool statusChanged = statusHeaderRevision != statusHeaderRevision_;
    const bool dragging = drag_ != DragNone;
    const auto now = lv_tick_get();
    const bool clockChanged = now - clockTick_ >= 1000U;
    if(clockChanged) {
        clockTick_ = now;
    }
    if(stateChanged || statusChanged) {
        lv_obj_invalidate(status_);
    }
    else if(clockChanged) {
        const auto clock = ui::pixelArea(kStatusX + 930, 0, kStatusX + 1059, kToolbarH - 1);
        lv_obj_invalidate_area(status_, &clock);
    }
    if(stateChanged || (!directWaveformMode_ && (waveformChanged || busDataChanged)) ||
       hostBadge_.revision != hostBadgeRevision_ || dragging || wasDragging_) {
        lv_obj_invalidate(diagram_);
        hostBadgeRevision_ = hostBadge_.revision;
        busDataRevision_ = busDataRevision;
    }
    else if(directWaveformMode_) {
        const auto busNow = busDataChanged && busClockMs_ ? busClockMs_() : now;
        if(busDataChanged && busNow - busDataTick_ >= 100U) {
            const auto area = busTableArea();
            const auto table = ui::pixelArea(area.x1, area.y1, area.x2, area.y2);
            lv_obj_invalidate_area(diagram_, &table);
            const auto ribbon = busRibbonArea(computeGeometry());
            if(ribbon.x1 <= ribbon.x2) {
                const auto strip = ui::pixelArea(ribbon.x1, ribbon.y1, ribbon.x2, ribbon.y2);
                lv_obj_invalidate_area(diagram_, &strip);
            }
            busDataTick_ = busNow;
            busDataRevision_ = busDataRevision;
        }
        if(waveformChanged && clockChanged && model_.resultTableVisible()) {
            const auto strip = ui::pixelArea(0, kDiagramY + kDiagramH - kResultTableH,
                                             kScreenW - 1, kSignalBarY - 1);
            lv_obj_invalidate_area(diagram_, &strip);
        }
    }
    if(waveformChanged && model_.menuOpen() && model_.page() == MenuPage::Measurement) {
        lv_obj_invalidate(dialog_);
    }
    if(stateChanged && keyboardOpen_) lv_obj_invalidate(keyboard_);

    const bool visibilityChanged = stateChanged && syncMenuVisibility();
    const std::array<lv_obj_t*, 4> chrome{{toolbar_, signalBar_, nav_, dialog_}};
    const std::array<int, 4> pressed{{pressedToolbar_, pressedSignal_, pressedNav_, pressedTile_}};
    for(std::size_t i = 0; i < chrome.size(); ++i) {
        if((stateChanged || pressed[i] != pressed_[i]) &&
           (i < 2 || (model_.menuOpen() && !visibilityChanged))) {
            lv_obj_invalidate(chrome[i]);
        }
    }
    pressed_ = pressed;
    wasDragging_ = dragging;
    revision_ = revision;
    statusHeaderRevision_ = statusHeaderRevision;
    waveformRevision_ = waveform;
}

void ScopeView::setDirectWaveformMode(bool enabled)
{
    if(directWaveformMode_ == enabled) {
        return;
    }
    directWaveformMode_ = enabled;
    traceRevision_ = 0;
    if(diagram_ != nullptr) {
        lv_obj_invalidate(diagram_);
    }
}

void ScopeView::invalidateDiagram()
{
    lv_obj_invalidate(diagram_);
}

DiagramGeometry ScopeView::diagramGeometry() const
{
    return computeGeometry();
}

void ScopeView::setHostBadge(const HostBadgeState& badge)
{
    hostBadge_ = badge;
    if(diagram_ != nullptr) {
        lv_obj_invalidate(diagram_);
    }
}

void ScopeView::setHostActionHandler(HostActionHandler handler, void* context)
{
    hostActionHandler_ = handler;
    hostActionContext_ = context;
}

void ScopeView::refreshTimer(lv_timer_t* timer)
{
    auto* view = static_cast<ScopeView*>(lv_timer_get_user_data(timer));
    if(view != nullptr) {
        view->refresh();
    }
}

void ScopeView::setMenuVisible(bool visible)
{
    if(model_.menuOpen() != visible) {
        model_.dispatch(UiAction::ToggleMenu);
    }
    refresh();
}

void ScopeView::setDiagramSetIndex(int index)
{
    while(static_cast<int>(model_.diagramSets().size()) <= index) {
        const auto count = model_.diagramSets().size();
        model_.dispatch(UiAction::AddDiagramSet);
        if(model_.diagramSets().size() == count) {
            break;
        }
    }
    model_.dispatch(UiAction::SelectDiagramSet, index);
    refresh();
}

lv_point_t ScopeView::pointerOf(lv_event_t* event)
{
    return currentPointer(event);
}

HitRegion* ScopeView::hitAt(std::vector<HitRegion>& regions, const lv_point_t& point)
{
    /* Later regions sit on top of earlier ones. */
    for(auto it = regions.rbegin(); it != regions.rend(); ++it) {
        if(point.x >= it->area.x1 && point.x <= it->area.x2 &&
           point.y >= it->area.y1 && point.y <= it->area.y2) {
            return &*it;
        }
    }
    return nullptr;
}

} // namespace freescope
