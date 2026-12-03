#pragma once

#include <cstddef>

namespace freescope {

constexpr std::size_t kHistoryCapacity = 64;
constexpr std::size_t kDiagramSetCapacity = 8;
constexpr std::size_t kDiagramCapacity = 5;
constexpr std::size_t kAnalysisCapacity = 20;
constexpr std::size_t kDialogTileCapacity = 32;
constexpr std::size_t kDialogSectionCapacity = 8;
constexpr std::size_t kResultCellCapacity = 72;
constexpr std::size_t kNavItemCapacity = 12;
constexpr std::size_t kActivatorCapacity = 3;
constexpr std::size_t kMeasurementCapacity = 8;
constexpr std::size_t kNotificationCapacity = 16;
constexpr std::size_t kVisibleSettingsSlotCount = 3;
constexpr std::size_t kSettingsSlotCount = 10;
constexpr std::size_t kSettingsBufferCapacity = 32768;
constexpr std::size_t kSettingsSnapshotCapacity = 4096;
constexpr std::size_t kUndoCapacity = 2;
constexpr std::size_t kRedoCapacity = 2;

} // namespace freescope
