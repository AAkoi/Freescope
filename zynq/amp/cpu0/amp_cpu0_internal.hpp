#pragma once

#include "scope_model.hpp"

#include <cstddef>
#include <cstdint>

namespace freescope {

class ScopeView;

namespace amp {

class Stm32LinkBridge;

namespace cpu0 {

inline constexpr std::uint32_t kWidth = 2160u;
inline constexpr std::uintptr_t kFramebufferAddress = 0x10000000u;
inline constexpr std::uintptr_t kBackgroundAddress = 0x10500000u;
inline constexpr std::uintptr_t kIpcAddress = 0x0F000000u;

extern ScopeModel model;
extern Stm32LinkBridge stm32_link;
extern ScopeView* view;

extern bool single_shot_armed;
extern std::uint64_t single_armed_rev;
extern bool deep_config_dirty;
extern std::size_t deep_last_depth;
extern double deep_last_tb;
extern std::size_t g_roll_sample_offset;

const ExternalCaptureView& activeCaptureView();
double maxActiveTimebase(const ScopeModel& m);
void prepareInstrumentAutoSet();
bool selectInstrumentHistoryFrame(std::uint64_t frameIndex);
void updateRollOffset(std::uint32_t nowUs);
bool stepAcquisition(std::uint64_t nowCycles);
void invalidateUiRevision();
void refreshFrame();
void runWavesBench(char* response, std::size_t capacity);
bool applyCommand(const char* command, char* response, std::size_t capacity);
void publishUi();
void publishWave(std::uint32_t timestampUs);

} // namespace cpu0
} // namespace amp
} // namespace freescope
