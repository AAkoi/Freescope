#pragma once

#include <cstddef>
#include <cstdint>

#include "lvgl.h"

namespace freescope::platform {

lv_display_t* createDisplay(int width, int height);
bool attachInput(lv_display_t* display, lv_group_t* group);
int takeEncoderSteps();

std::uint32_t ticksMs();
double monotonicSeconds();
void sleepMs(std::uint32_t milliseconds);

/* Store one opaque settings block. Zero bytes read denotes missing or failed storage. */
std::size_t readStorage(std::uint8_t* buffer, std::size_t capacity);
bool writeStorage(const std::uint8_t* buffer, std::size_t size);

bool screenshot(lv_display_t* display, const char* path);

} // namespace freescope::platform
