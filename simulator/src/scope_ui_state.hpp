#pragma once

#include "fixed.hpp"
#include "scope_limits.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

namespace freescope {

enum class ToolbarCommand {
    Undo,
    Redo,
    Measure,
    Zoom,
    Annotate,
    AddSpectrum,
    Delete,
    AddCursor,
    RunStop,
    Preset,
    Settings,
};

struct ToolbarItemState {
    bool enabled = true;
    bool active = false;
};

enum class NotificationSeverity { Info, Warning, Error };

struct StatusHeaderState {
    std::size_t triggerChannel = 0;
    Text16 triggerType;
    Text24 triggerLevel;
    Text16 triggerMode;
    Text16 triggerState;
    Text16 triggerSlope;
    bool triggerRising = true;
    Text24 timePerDiv;
    Text24 horizontalPos;
    Text24 sampleRate;
    Text16 recordLength;
    Text24 acquisitionMode;
    Text16 history;
    int notificationCount = 0;
    NotificationSeverity notificationSeverity = NotificationSeverity::Info;
    Text16 date;
    Text16 time;
};

struct SignalCardState {
    Text8 name;
    bool enabled = false;
    bool selected = false;
    Text24 scale;
    Text24 offset;
    Text16 bandwidth;
    Text24 coupling;
};

struct ActivatorState {
    Text16 label;
    bool plus = true;
    bool active = false;
};

struct DiagramSetState {
    Text32 name;
    StaticVector<std::uint32_t, kDiagramCapacity> masks;

    bool operator==(const DiagramSetState& other) const
    {
        return name == other.name && masks == other.masks;
    }
};

enum class DropZone { Overlay, Left, Right, Above, Below };
enum class TileKind { Toggle, Value, Slider, Dropdown, Text, Action, Slot, MeasurementItem };

struct DropdownOptionList {
    std::array<std::string_view, 16> labels{};
    std::size_t count = 0;
    int selected = 0;
};

struct NotificationItem {
    NotificationSeverity severity = NotificationSeverity::Info;
    double timestampSeconds = 0.0;
    Text64 text;
    bool unread = true;
};

struct ToastState {
    Text64 text;
    double remainingSeconds = 0.0;
    bool visible = false;
};

struct SaveRecallSlotState {
    bool saved = false;
    Text48 summary;
};

struct DialogTile {
    Text32 title;
    Text64 value;
    TileKind kind = TileKind::Value;
    bool on = false;
    bool enabled = true;
    int column = 0;
    int row = 0;
    int columnSpan = 1;
    int valuePercent = -1;
};

struct DialogState {
    Text24 title;
    StaticVector<Text8, 4> channelTabs;
    StaticVector<bool, 4> channelTabEnabled;
    int activeChannelTab = -1;
    StaticVector<Text24, kDialogSectionCapacity> sections;
    int activeSection = 0;
    StaticVector<DialogTile, kDialogTileCapacity> tiles;
};

struct ResultCell {
    Text24 first;
    Text64 second;
};

struct ResultTableState {
    bool visible = false;
    Text32 title;
    StaticVector<ResultCell, kResultCellCapacity> cells;
};

struct ZoomState {
    bool active = false;
    double centerFraction = 0.5;
    double widthFraction = 0.2;
    double secondsPerDivision = 0.0;
};

struct NavItemState {
    Text24 label;
    int page = -1;
    bool enabled = true;
    bool selected = false;
};

} // namespace freescope
