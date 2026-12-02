#include "pc_host/host_controller.hpp"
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

    pc_host::HostController host(options.transport);
    struct UiHostBinding {
        pc_host::HostController* host;
        ScopeModel* model;
        ScopeView* view;
    } binding{&host, &model, &view};

    view.setHostActionHandler(
        [](HostUiEvent event, const char* arg, void* ctx) {
            auto* b = static_cast<UiHostBinding*>(ctx);
            switch(event) {
                case HostUiEvent::ToggleLiveMode:
                    b->host->toggleLiveMode(*b->model, *b->view);
                    break;
                case HostUiEvent::ToggleRecord:
                    b->host->toggleRecording(*b->view);
                    break;
                case HostUiEvent::SelectModeSim:
                    b->host->setMode(pc_host::DeviceMode::Sim, *b->model, *b->view);
                    break;
                case HostUiEvent::SelectModeMock:
                    b->host->setMode(pc_host::DeviceMode::Mock, *b->model, *b->view);
                    break;
                case HostUiEvent::SelectModeTcp:
                    b->host->setMode(pc_host::DeviceMode::Tcp, *b->model, *b->view);
                    break;
                case HostUiEvent::SelectModeUsb3:
                    b->host->setMode(pc_host::DeviceMode::Usb3, *b->model, *b->view);
                    break;
                case HostUiEvent::Reconnect:
                    b->host->reconnect(*b->model, *b->view);
                    break;
                case HostUiEvent::SetHostIp:
                    if(arg != nullptr) b->host->setHostIp(arg, *b->model, *b->view);
                    break;
            }
        },
        &binding);

    applyLaunchActions(model, view, options);
    host.attach(model, view);

    if(options.benchFrames != 0) {
        host.shutdown(model);
        runBenchmark(model, view, display, options.benchFrames);
        return 0;
    }
    if(!options.capturePath.empty()) {
        const int targetFrames = options.waitFrames > 0 ? options.waitFrames : (host.isLiveMode() ? 5 : 0);
        if(host.isLiveMode() && targetFrames > 0) {
            const double deadline = platform::monotonicSeconds() + 5.0;
            double prev = platform::monotonicSeconds();
            while(platform::monotonicSeconds() < deadline &&
                  host.ingestedFrameCount() < static_cast<std::uint64_t>(targetFrames)) {
                const double now = platform::monotonicSeconds();
                host.tick(model, view, std::min(now - prev, 0.1));
                prev = now;
                view.refresh();
                lv_timer_handler();
                platform::sleepMs(10);
            }
            /* One extra tick to refresh badge telemetry before capture. */
            host.tick(model, view, 0.25);
        }
        view.refresh();
        lv_refr_now(display);
        for(const auto& click : options.clicks) {
            platform::injectClick(display, click.first, click.second);
            host.tick(model, view, 0.05);
        }
        view.refresh();
        lv_refr_now(display);
        const bool saved = platform::screenshot(display, options.capturePath.c_str());
        host.shutdown(model);
        return saved ? 0 : 1;
    }

    double previous = platform::monotonicSeconds();
    while(true) {
        const double now = platform::monotonicSeconds();
        host.tick(model, view, std::min(now - previous, 0.1));
        previous = now;
        const int steps = platform::takeEncoderSteps();
        if(steps != 0) {
            if(model.menuOpen()) {
                view.knobTurn(steps);
            }
            else if(platform::takeEncoderShiftHeld()) {
                model.stepChannelScale(-steps);
                view.refresh();
            }
            else {
                model.stepTimebasePublic(-steps);
                view.refresh();
            }
        }
        lv_timer_handler();
        platform::sleepMs(5);
    }
}
