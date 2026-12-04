#pragma once

#include "platform.hpp"

#include <cstdint>
#include <vector>

namespace freescope::storage::sim {
class PcStorageHost;
}

namespace freescope::platform {

bool initialize(bool softwareRenderer);
bool takeEncoderShiftHeld();
void getLastWheelPointer(int& x, int& y);
double fitWindowScale(int designWidth, int designHeight);
void injectClick(lv_display_t* display, int x, int y);
std::size_t processWorkingSet();

storage::sim::PcStorageHost& storageHost();
bool captureDisplayRgb565(lv_display_t* display, std::uint32_t& outW, std::uint32_t& outH,
                          std::vector<std::uint16_t>& outRgb565);

} // namespace freescope::platform
