#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "lvgl.h"
#include "scope_model.hpp"
#include "scope_ui_state.hpp"
#include "fixed.hpp"
#include "ui_theme.hpp"

namespace freescope {

/* Screen-space rectangle that reacts to the pointer. */
struct HitRegion {
    lv_area_t area;
    int kind;
    int a;
    int b;
};

enum DiagramHitKind { HitDiagramSelect = 1, HitDiagramClose = 2, HitDiagramAdd = 3,
                      HitInfoPanel = 10, HitInfoClear = 11, HitToast = 12,
                      HitHostToggle = 20, HitHostRecord = 21,
                      HitHostPanel = 22, HitHostPanelClose = 23, HitHostMode = 24,
                      HitHostIpEdit = 25, HitHostIpPreset = 26,
                      HitHostReconnect = 27, HitHostFallbackSim = 28,
                      HitHostUsb3Preset = 29,
                      HitStatsPrev = 30, HitStatsNext = 31,
                      HitBusPrev = 32, HitBusNext = 33, HitBusTable = 34,
                      HitHostUsb3Export = 35, HitHostUsb3Unplug = 36,
                      HitOverlayPassive = 37, HitChannelLabel = 38 };

enum class HostUiEvent {
    ToggleLiveMode,
    ToggleRecord,
    SelectModeSim,
    SelectModeMock,
    SelectModeTcp,
    SelectModeUsb3,
    Reconnect,
    SetHostIp,
    SetUsb3Target,
    Usb3Export10M,
    Usb3SimulateUnplug,
};

struct HostBadgeState {
    bool visible = false;
    bool liveMode = false;
    bool connected = false;
    bool warning = false;
    bool recording = false;
    bool canRecord = false;
    int modeIndex = 0; /* 0=Sim, 1=Mock, 2=Tcp, 3=Usb3 */
    std::string modeLabel = "SIM";
    std::string detailText;
    std::string hostIp = "192.168.2.1";
    std::uint16_t ctrlPort = 5025;
    std::uint16_t dataPort = 5026;
    std::string idnText;
    std::string statsText;
    std::string recordPath = "freescope-capture.fsw";
    std::string usb3Target = "virtual://ch32-v3";
    bool usb3Exporting = false;
    bool usb3ExportResumable = false;
    bool usb3CanExport = false;
    bool usb3CanSimulateUnplug = false;
    std::string usb3ExportText;
    std::uint64_t revision = 0;
};

using HostActionHandler = void (*)(HostUiEvent event, const char* arg, void* context);

struct DiagramGeometry {
    std::array<lv_area_t, 4> areas{};
    std::array<std::uint32_t, 4> masks{};
    int count = 0;
    lv_area_t bounds{};
    int splitX = 0;
    int splitY = 0;
};

class ScopeView {
public:
    ScopeView(ScopeModel& model, lv_group_t* inputGroup,
              std::uint32_t (*busClockMs)() = nullptr);
    void build();
    void refresh();
    void setMenuVisible(bool visible);
    void setDiagramSetIndex(int index);
    void knobTurn(int steps);
    void countDrawTasks(std::uint64_t& counter);
    void setDirectWaveformMode(bool enabled);
    void invalidateDiagram();
    DiagramGeometry diagramGeometry() const;
    bool selectPaneAtScreenPoint(int x, int y);
    bool notificationsOpen() const { return infoOpen_; }
    bool keyboardOpen() const { return keyboardOpen_; }
    lv_area_t busTableArea() const;
    lv_area_t busRibbonArea(const DiagramGeometry& geometry) const;
    void setHostBadge(const HostBadgeState& badge);
    void setHostActionHandler(HostActionHandler handler, void* context);

private:
    enum DragKind { DragNone, DragSplitX, DragSplitY, DragPan, DragChannelCard,
                    DragZoomCenter, DragZoomLeft, DragZoomRight, DragZoomPane,
                    DragCursor, DragCursorY, DragTriggerLevel, DragChannelLabel };

    /* widgets, created in scope_view.cpp */
    lv_obj_t* createSurface(int x, int y, int w, int h, lv_event_cb_t draw, lv_event_cb_t input);
    template<void (ScopeView::*Draw)(lv_layer_t*)> static void drawSurface(lv_event_t* event);
    bool syncMenuVisibility();
    HitRegion* hitAt(std::vector<HitRegion>& regions, const lv_point_t& point);
    static lv_point_t pointerOf(lv_event_t* event);
    static void refreshTimer(lv_timer_t* timer);

    /* toolbar and status header, view_toolbar.cpp */
    static void toolbarInput(lv_event_t* event);
    static void statusInput(lv_event_t* event);
    void drawToolbar(lv_layer_t* layer);
    void drawStatus(lv_layer_t* layer);
    void onToolbarInput(lv_event_code_t code, const lv_point_t& point);
    void onStatusInput(lv_event_code_t code, const lv_point_t& point);

    /* diagrams, view_diagrams.cpp / view_traces.cpp / view_interact.cpp */
    static void diagramInput(lv_event_t* event);
    DiagramGeometry computeGeometry() const;
    int resultTableHeight() const;
    void drawDiagrams(lv_layer_t* layer);
    void drawDiagramPane(lv_layer_t* layer, const DiagramGeometry& geometry, int slot);
    void prepareTraces(const DiagramGeometry& geometry);
    void drawTraces(lv_layer_t* layer, int slot);
    void drawBusRibbon(lv_layer_t* layer, const lv_area_t& area);
    void drawMarkers(lv_layer_t* layer, const lv_area_t& area, std::uint32_t mask, int slot);
    void drawOverlays(lv_layer_t* layer, const DiagramGeometry& geometry);
    void drawSpectrumPane(lv_layer_t* layer, const lv_area_t& area, bool belowTopStrip, bool zoomActive);
    void drawTabs(lv_layer_t* layer, const DiagramGeometry& geometry);
    void drawResultTable(lv_layer_t* layer);
    void drawBusTable(lv_layer_t* layer);
    void drawNotificationPopover(lv_layer_t* layer);
    void drawHostConnectionPopover(lv_layer_t* layer);
    void drawToast(lv_layer_t* layer);
    void drawDropPreview(lv_layer_t* layer, const DiagramGeometry& geometry);
    void onDiagramInput(lv_event_code_t code, const lv_point_t& point);
    int paneAt(const DiagramGeometry& geometry, const lv_point_t& point) const;
    int selectedPaneSlot(const DiagramGeometry& geometry) const;

    /* signal bar, view_signalbar.cpp */
    static void signalInput(lv_event_t* event);
    void drawSignalBar(lv_layer_t* layer);
    void onSignalInput(lv_event_code_t code, const lv_point_t& point);
    void finishChannelDrag(const lv_point_t& point);

    /* menu overlay, view_menu.cpp */
    static void navInput(lv_event_t* event);
    static void dialogInput(lv_event_t* event);
    static void keyboardInput(lv_event_t* event);
    void drawNav(lv_layer_t* layer);
    void drawDialog(lv_layer_t* layer);
    void drawKeyboard(lv_layer_t* layer);
    void onNavInput(lv_event_code_t code, const lv_point_t& point);
    void onDialogInput(lv_event_code_t code, const lv_point_t& point);
    void updateDialogSlider(int tileIndex, int pointerX);
    void onKeyboardInput(lv_event_code_t code, const lv_point_t& point, std::uint32_t key);
    void toggleKeyboard();
    void openKeyboard(int tileIndex);
    void openNumericKeypad(int tileIndex);
    void openHostIpKeyboard();
    void openNavSearchKeyboard();
    void closeKeyboard(bool commit);
    void appendKeyboardText(char value);

    ScopeModel& model_;
    lv_group_t* inputGroup_;
    std::uint32_t (*busClockMs_)();
    lv_obj_t* toolbar_ = nullptr;
    lv_obj_t* status_ = nullptr;
    lv_obj_t* diagram_ = nullptr;
    lv_obj_t* signalBar_ = nullptr;
    lv_obj_t* nav_ = nullptr;
    lv_obj_t* dialog_ = nullptr;
    lv_obj_t* keyboard_ = nullptr;

    std::vector<HitRegion> toolbarHits_;
    std::vector<HitRegion> diagramHits_;
    std::vector<HitRegion> signalHits_;
    std::vector<HitRegion> navHits_;
    std::vector<HitRegion> dialogHits_;

    std::vector<std::uint32_t> tracePixels_;
    std::array<lv_image_dsc_t, 4> traceImages_{};
    DiagramGeometry traceGeometry_{};
    std::uint64_t traceRevision_ = 0;
    std::uint64_t traceWaveformRevision_ = 0;
    std::uint64_t traceAxisHash_ = 0;
    std::uint32_t tracePersistenceGen_ = 0;
    PersistenceMode tracePersistenceMode_ = PersistenceMode::Off;
    TraceStyle traceStyle_ = TraceStyle::Vectors;
    std::uint64_t statusHeaderRevision_ = 0;
#if !defined(__arm__)
    struct PcAcqChannelAccum {
        int width = 0;
        int height = 0;
        std::uint32_t frameCount = 0;
        std::vector<float> avgRow;
        std::vector<float> envMinRow;
        std::vector<float> envMaxRow;
    };
    std::array<PcAcqChannelAccum, kChannelCount> pcAcqAccum_{};
#endif

    double verticalSplit_ = 0.5;
    double horizontalSplit_ = 0.5;
    int pressedToolbar_ = -1;
    int pressedTile_ = -1;
    int pressedNav_ = -1;
    int pressedSignal_ = -1;
    int sliderDrag_ = -1;

    std::uint64_t revision_ = 0;
    std::uint64_t busDataRevision_ = 0;
    std::uint64_t waveformRevision_ = 0;
    std::uint32_t busDataTick_ = 0;
    std::uint32_t clockTick_ = 0;
    std::array<int, 4> pressed_{{-1, -1, -1, -1}};
    bool wasDragging_ = false;
    bool directWaveformMode_ = false;
    bool statisticsTab_ = false;
    int statsPage_ = 0;
    lv_opa_t dialogOpacity_ = LV_OPA_COVER;
    bool dialogOpacityDrag_ = false;
    bool infoOpen_ = false;
    bool hostPanelOpen_ = false;
    bool keyboardOpen_ = false;
    bool keyboardNumericMode_ = false;
    ValueUnitKind keyboardUnitKind_ = ValueUnitKind::None;
    bool keyboardCaps_ = false;
    int keyboardTileIndex_ = -1;
    int lastTextTapTile_ = -1;
    std::uint32_t lastTextTapTick_ = 0;
    Text64 keyboardBuffer_;
    int openDropdownTile_ = -1;
    MenuPage dropdownPage_ = MenuPage::Vertical;
    int dropdownSection_ = 0;

    DragKind drag_ = DragNone;
    lv_point_t dragStart_{0, 0};
    lv_point_t dragNow_{0, 0};
    double dragOrigin_ = 0.0;
    double dragOriginV_ = 0.0;
    double dragZoomCenter_ = 0.5;
    double dragZoomWidth_ = 0.2;
    int dragAxis_ = 0;
    int dragChannel_ = -1;
    int dragLabelSlot_ = 0;
    int dragLabelOffX_ = 0;
    int dragLabelOffY_ = 0;
    bool dragMoved_ = false;
    int dropPane_ = -1;
    DropZone dropZone_ = DropZone::Overlay;

    HostBadgeState hostBadge_{};
    std::uint64_t hostBadgeRevision_ = 0;
    HostActionHandler hostActionHandler_ = nullptr;
    void* hostActionContext_ = nullptr;
};

} // namespace freescope
