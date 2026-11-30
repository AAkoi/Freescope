#include "platform_cli.hpp"
#include "platform_pc.hpp"
#include "scope_model.hpp"
#include "scope_view.hpp"
#include "ui_theme.hpp"

#include <algorithm>
#include <iostream>

int main(int argc, char** argv)
{
    using namespace freescope;

    LaunchOptions options;
    if(!parseLaunchOptions(argc, argv, options)) {
        return 0;
    }

    const bool softwareRenderer = !options.capturePath.empty() || options.benchFrames != 0;
    if(!platform::initialize(softwareRenderer)) {
        return 1;
    }
    const bool fit = options.windowScale == WindowScale::Automatic ||
                     (options.windowScale == WindowScale::Default && !softwareRenderer);
    ui::scale.factor = options.scale > 0.0 ? options.scale :
        (fit ? platform::fitWindowScale(ui::kScreenW, ui::kScreenH) : 1.0);

    lv_init();
    ui::initFonts();
    auto* display = platform::createDisplay(ui::px(ui::kScreenW), ui::px(ui::kScreenH));
    if(display == nullptr) {
        return 1;
    }
    auto* group = lv_group_create();
    lv_group_set_default(group);
    if(group == nullptr || !platform::attachInput(display, group)) {
        std::cerr << "Unable to attach desktop input.\n";
        return 1;
    }

    ScopeModel model;
    ScopeView view(model, group);
    view.build();
    applyLaunchActions(model, view, options);

    if(options.benchFrames != 0) {
        runBenchmark(model, view, display, options.benchFrames);
        return 0;
    }
    if(!options.capturePath.empty()) {
        lv_refr_now(display);
        for(const auto& click : options.clicks) {
            platform::injectClick(display, click.first, click.second);
        }
        lv_refr_now(display);
        return platform::screenshot(display, options.capturePath.c_str()) ? 0 : 1;
    }

    double previous = platform::monotonicSeconds();
    while(true) {
        const double now = platform::monotonicSeconds();
        model.advance(std::min(now - previous, 0.1));
        previous = now;
        const int steps = platform::takeEncoderSteps();
        if(steps != 0) {
            view.knobTurn(steps);
        }
        lv_timer_handler();
        platform::sleepMs(5);
    }
}
