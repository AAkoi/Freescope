#pragma once

#include "platform.hpp"

namespace freescope::platform {

bool initialize(bool softwareRenderer);
bool takeEncoderShiftHeld();
double fitWindowScale(int designWidth, int designHeight);
void injectClick(lv_display_t* display, int x, int y);
std::size_t processWorkingSet();

} // namespace freescope::platform
