#pragma once

#include <string>
#include <utility>
#include <vector>

#include "lvgl.h"
#include "pc_host/transport.hpp"

namespace freescope {

class ScopeModel;
class ScopeView;

enum class WindowScale { Default, Automatic, PixelNative };

struct LaunchOptions {
    double scale = 0.0;
    WindowScale windowScale = WindowScale::Default;
    int benchFrames = 0;
    int page = -1;
    std::vector<std::string> actions;
    std::vector<std::pair<int, int>> clicks;
    std::string capturePath;
    bool menuOpen = false;
    int layoutIndex = 0;
    int waitFrames = 0;
    pc_host::TransportConfig transport{};
};

bool parseLaunchOptions(int argc, char** argv, LaunchOptions& options);
void applyLaunchActions(ScopeModel& model, ScopeView& view, const LaunchOptions& options);
void runBenchmark(ScopeModel& model, ScopeView& view, lv_display_t* display, int frames);

} // namespace freescope
