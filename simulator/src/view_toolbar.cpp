#include "scope_view.hpp"

#include "ui_draw.hpp"

namespace freescope {
using namespace ui;

namespace {

struct ToolSpec {
    ToolbarCommand command;
    Icon icon;
    const char* caption;
    bool twoLines;
};

constexpr ToolSpec kTools[] = {
    {ToolbarCommand::Undo, Icon::Undo, "Undo", false},
    {ToolbarCommand::Redo, Icon::Redo, "Redo", false},
    {ToolbarCommand::Measure, Icon::Measure, "Measure", false},
    {ToolbarCommand::Zoom, Icon::Zoom, "Zoom", false},
    {ToolbarCommand::Annotate, Icon::Annotate, "Annotate", false},
    {ToolbarCommand::AddSpectrum, Icon::AddSpectrum, "Add\nSpectrum", true},
    {ToolbarCommand::Delete, Icon::Delete, "Delete", false},
    {ToolbarCommand::AddCursor, Icon::AddCursor, "Add\nCursor", true},
    {ToolbarCommand::RunStop, Icon::Run, "Run /\nStop", true},
    {ToolbarCommand::Preset, Icon::Preset, "Preset", false},
};

constexpr int kGearW = 56;
constexpr int kToolbarGroupGap = 6;
constexpr std::array<std::size_t, 4> kGroupStarts{{2, 6, 8, 10}};

/* The toolbar surface ends where the status header begins. */
constexpr int kToolbarWidth = kStatusX;

constexpr int toolbarItemX(std::size_t index)
{
    int x = static_cast<int>(index) * kToolButtonW;
    for(const std::size_t groupStart : kGroupStarts) {
        if(index >= groupStart) x += kToolbarGroupGap;
    }
    return x;
}

} // namespace

void ScopeView::toolbarInput(lv_event_t* event)
{
    auto* view = static_cast<ScopeView*>(lv_event_get_user_data(event));
    view->onToolbarInput(lv_event_get_code(event), pointerOf(event));
}

void ScopeView::drawToolbar(lv_layer_t* layer)
{
    toolbarHits_.clear();
    const lv_font_t* caption = font(FontSize::Tiny);
    /* The band is filled first so the unused tail beside the status header
       stays Slate Steel. */
    fillRect(layer, 0, 0, kToolbarWidth - 1, kToolbarH - 1, slateSteel());
    for(const std::size_t groupStart : kGroupStarts) {
        const int gapX = toolbarItemX(groupStart) - kToolbarGroupGap;
        fillRect(layer, gapX, 0, gapX + kToolbarGroupGap - 1, kToolbarH - 1, hex(0x000000));
    }
    for(std::size_t index = 0; index < std::size(kTools); ++index) {
        const ToolSpec& tool = kTools[index];
        const int x = toolbarItemX(index);
        const ToolbarItemState state = model_.toolbarState(tool.command);
        const bool pressed = pressedToolbar_ == static_cast<int>(tool.command);
        const lv_color_t fill = pressed ? pressedBlue() : (state.active && tool.command != ToolbarCommand::RunStop ? accent() : slateSteel());
        fillRect(layer, x, 0, x + kToolButtonW - 1, kToolbarH - 1, fill);
        fillRect(layer, x + kToolButtonW - 1, 0, x + kToolButtonW - 1, kToolbarH - 1, deepSlate());
        const lv_color_t ink = state.enabled ? textPrimary() : textDisabled();

        Icon icon = tool.icon;
        lv_color_t iconColor = ink;
        if(tool.command == ToolbarCommand::RunStop) {
            const bool running = model_.isRunning();
            icon = running ? Icon::Run : Icon::Stop;
            iconColor = running ? runGreen() : stopRed();
        }
        drawIcon(layer, icon, x + kToolButtonW / 2, 22, iconColor);
        drawText(layer, tool.caption, x, tool.twoLines ? 42 : 61, kToolButtonW - 1, caption,
                 ink, LV_TEXT_ALIGN_CENTER);
        toolbarHits_.push_back({{x, 0, x + kToolButtonW - 1, kToolbarH - 1},
                                static_cast<int>(tool.command), state.enabled ? 1 : 0, 0});
    }

    const int x = toolbarItemX(std::size(kTools));
    const bool gearPressed = pressedToolbar_ == static_cast<int>(ToolbarCommand::Settings);
    const bool gearOn = model_.toolbarState(ToolbarCommand::Settings).active;
    fillRect(layer, x, 0, x + kGearW - 1, kToolbarH / 2 - 1,
             gearPressed ? pressedBlue() : (gearOn ? accent() : slateSteel()));
    fillRect(layer, x, kToolbarH / 2, x + kGearW - 1, kToolbarH - 1, slateSteel());
    fillRect(layer, x, kToolbarH / 2 - 1, x + kGearW - 1, kToolbarH / 2 - 1, deepSlate());
    drawIcon(layer, Icon::Gear, x + kGearW / 2, 20, textPrimary(), 0.8);
    drawIcon(layer, Icon::Chevron, x + kGearW / 2, 62, textPrimary(), 0.9);
    toolbarHits_.push_back({{x, 0, x + kGearW - 1, kToolbarH / 2 - 1},
                            static_cast<int>(ToolbarCommand::Settings), 1, 0});
}

void ScopeView::onToolbarInput(lv_event_code_t code, const lv_point_t& point)
{
    HitRegion* hit = hitAt(toolbarHits_, point);
    if(code == LV_EVENT_PRESSED) {
        pressedToolbar_ = (hit != nullptr && hit->a != 0) ? hit->kind : -1;
    }
    else if(code == LV_EVENT_RELEASED) {
        const int pressed = pressedToolbar_;
        pressedToolbar_ = -1;
        if(hit != nullptr && hit->kind == pressed && hit->a != 0) {
            model_.dispatch(UiAction::Toolbar, pressed);
        }
    }
    else if(code == LV_EVENT_PRESS_LOST) {
        pressedToolbar_ = -1;
    }
    refresh();
}

} // namespace freescope
