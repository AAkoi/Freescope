#pragma once

#include <cstddef>
#include <cstdint>

#include "lvgl.h"

namespace freescope::c4 {

struct FlushStats {
    std::uint64_t flush_calls = 0;
    std::uint64_t dirty_pixels = 0;
    std::uint64_t cache_lines = 0;
    std::uint64_t flush_copy_cycles = 0;
    std::uint64_t flush_clean_cycles = 0;
};

void initializeDisplay(std::uint16_t* framebuffer, bool partial);
void runLvglTimers();
void advanceTicks(std::uint32_t milliseconds);
std::uint32_t tickMilliseconds();
std::uint64_t timerCycles();
std::uint32_t timerFrequencyHz();
void resetFlushStats();
FlushStats flushStats();
void beginAllocationTracking();
void endAllocationTracking();
std::uint32_t allocationCount();

} // namespace freescope::c4
