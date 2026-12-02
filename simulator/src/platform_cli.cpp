#include "platform_cli.hpp"

#include "platform_pc.hpp"
#include "scope_model.hpp"
#include "scope_view.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace freescope {
namespace {

/* "--do name:a[:b]" replays a model action at startup (visual regression shots). */
void runScriptedAction(freescope::ScopeModel& model, const std::string& text)
{
    using freescope::UiAction;
    int a = 0;
    int b = 0;
    const auto colon = text.find(':');
    const std::string name = text.substr(0, colon);
    if(colon != std::string::npos) {
        a = std::atoi(text.c_str() + colon + 1);
        const auto second = text.find(':', colon + 1);
        if(second != std::string::npos) {
            b = std::atoi(text.c_str() + second + 1);
        }
    }
    if(name == "toolbar") model.dispatch(UiAction::Toolbar, a);
    else if(name == "page") model.dispatch(UiAction::SelectPage, a);
    else if(name == "section") model.dispatch(UiAction::SelectSection, a);
    else if(name == "channel") model.dispatch(UiAction::SelectChannel, a);
    else if(name == "toggle") model.dispatch(UiAction::ToggleChannel, a);
    else if(name == "tile") model.dispatch(UiAction::TileActivate, a, b);
    else if(name == "closemenu") model.dispatch(UiAction::CloseMenu);
    else if(name == "single") model.dispatch(UiAction::Single);
    else if(name == "advance") model.advance(a / 1000.0);
    else if(name == "drop") model.dropChannel(static_cast<std::size_t>(a), 0, static_cast<freescope::DropZone>(b));
    else std::cerr << "Unknown --do action: " << text << '\n';
}

bool parseScale(const char* value, double& scale)
{
    if(value == nullptr || *value == '\0') {
        return false;
    }

    char* end = nullptr;
    const double parsed = std::strtod(value, &end);
    if(end == value || *end != '\0' || !std::isfinite(parsed) || parsed < 0.4 || parsed > 1.0) {
        return false;
    }

    scale = parsed;
    return true;
}

std::uint32_t benchTick = 0;

std::uint32_t readBenchTick()
{
    return benchTick;
}

} // namespace

bool parseLaunchOptions(int argc, char** argv, LaunchOptions& options)
{
    for(int i = 1; i < argc; ++i) {
        const std::string argument = argv[i] != nullptr ? argv[i] : "";
        if(argument == "--native") {
            options.windowScale = WindowScale::Automatic;
        }
        else if(argument == "--pixel-native") {
            options.windowScale = WindowScale::PixelNative;
        }
        else if((argument == "--scale" || argument == "--zoom") && i + 1 < argc) {
            if(!parseScale(argv[++i], options.scale)) {
                std::cerr << "--scale expects a value between 0.4 and 1.0.\n";
                return false;
            }
        }
        else if(argument == "--capture" && i + 1 < argc) {
            options.capturePath = argv[++i] != nullptr ? argv[i] : "";
            if(options.capturePath.empty()) {
                std::cerr << "--capture expects a BMP file path.\n";
                return false;
            }
        }
        else if(argument == "--bench" && i + 1 < argc) {
            char* end = nullptr;
            const long frames = std::strtol(argv[++i], &end, 10);
            if(*end != '\0' || frames <= 0 || frames > 1000000) {
                std::cerr << "--bench expects a positive frame count up to 1000000.\n";
                return false;
            }
            options.benchFrames = static_cast<int>(frames);
        }
        else if(argument == "--menu") {
            options.menuOpen = true;
        }
        else if(argument == "--click" && i + 1 < argc) {
            int x = 0;
            int y = 0;
            if(std::sscanf(argv[++i], "%d,%d", &x, &y) != 2) {
                std::cerr << "--click expects x,y in canvas pixels.\n";
                return false;
            }
            options.clicks.emplace_back(x, y);
        }
        else if(argument == "--do" && i + 1 < argc) {
            options.actions.emplace_back(argv[++i]);
        }
        else if(argument == "--page" && i + 1 < argc) {
            options.page = std::atoi(argv[++i]);
            options.menuOpen = true;
        }
        else if(argument == "--layout" && i + 1 < argc) {
            const std::string value = argv[++i] != nullptr ? argv[i] : "";
            if(value == "1") {
                options.layoutIndex = 0;
            }
            else if(value == "2") {
                options.layoutIndex = 1;
            }
            else {
                std::cerr << "--layout expects 1 or 2.\n";
                return false;
            }
        }
        else if(argument == "--device" && i + 1 < argc) {
            const std::string value = argv[++i] != nullptr ? argv[i] : "";
            if(value == "sim") options.transport.mode = pc_host::DeviceMode::Sim;
            else if(value == "mock") options.transport.mode = pc_host::DeviceMode::Mock;
            else if(value == "tcp") options.transport.mode = pc_host::DeviceMode::Tcp;
            else if(value == "usb" || value == "usb3") options.transport.mode = pc_host::DeviceMode::Usb3;
            else {
                std::cerr << "--device expects sim, mock, tcp, or usb3.\n";
                return false;
            }
        }
        else if(argument == "--host" && i + 1 < argc) {
            options.transport.host = argv[++i] != nullptr ? argv[i] : "";
            if(options.transport.host.empty()) {
                std::cerr << "--host expects an IPv4 address.\n";
                return false;
            }
        }
        else if(argument == "--ctrl-port" && i + 1 < argc) {
            const int port = std::atoi(argv[++i]);
            if(port <= 0 || port > 65535) {
                std::cerr << "--ctrl-port expects 1..65535.\n";
                return false;
            }
            options.transport.ctrlPort = static_cast<std::uint16_t>(port);
        }
        else if(argument == "--data-port" && i + 1 < argc) {
            const int port = std::atoi(argv[++i]);
            if(port <= 0 || port > 65535) {
                std::cerr << "--data-port expects 1..65535.\n";
                return false;
            }
            options.transport.dataPort = static_cast<std::uint16_t>(port);
        }
        else if(argument == "--stream-fps" && i + 1 < argc) {
            const int fps = std::atoi(argv[++i]);
            if(fps < 1 || fps > 1000) {
                std::cerr << "--stream-fps expects 1..1000.\n";
                return false;
            }
            options.transport.streamFps = fps;
        }
        else if(argument == "--stream-depth" && i + 1 < argc) {
            const int depth = std::atoi(argv[++i]);
            if(depth < 64 || depth > 16384) {
                std::cerr << "--stream-depth expects 64..16384.\n";
                return false;
            }
            options.transport.streamDepth = depth;
        }
        else if(argument == "--no-crc") {
            options.transport.crcEnabled = false;
        }
        else if(argument == "--record" && i + 1 < argc) {
            options.transport.recordPath = argv[++i] != nullptr ? argv[i] : "";
        }
        else if(argument == "--wait-frames" && i + 1 < argc) {
            const int n = std::atoi(argv[++i]);
            if(n < 0 || n > 100000) {
                std::cerr << "--wait-frames expects 0..100000.\n";
                return false;
            }
            options.waitFrames = n;
        }
        else if(argument == "--help" || argument == "-h") {
            std::cout << "Freescope PC Host / Simulator options:\n"
                      << "  --device <sim|mock|tcp|usb3>  select offline simulator or live transport (default: sim)\n"
                      << "  --host <ip>                   Zynq IPv4 address for --device tcp (default: 192.168.2.1)\n"
                      << "  --ctrl-port <port>            SCPI control TCP port (default: 5025)\n"
                      << "  --data-port <port>            waveform stream TCP port (default: 5026)\n"
                      << "  --stream-fps <1..1000>        requested live waveform FPS (default: 60)\n"
                      << "  --stream-depth <64..16384>    requested points per channel (default: 1024)\n"
                      << "  --no-crc                      disable per-frame IEEE CRC32 on live stream\n"
                      << "  --record <file.fsw>           record raw binary wave frames directly from I/O thread\n"
                      << "  --wait-frames <N>             wait for N live frames before --capture exits\n"
                      << "  --native                      fit the native 2:1 canvas to the current display\n"
                      << "  --pixel-native                open the 2160x1080 canvas at 1:1 pixels\n"
                      << "  --scale <0.4..1.0>            set an explicit render scale\n"
                      << "  --menu                        open the menu overlay\n"
                      << "  --page <N>                    open menu page N\n"
                      << "  --layout <1|2>                select a Diagram Set\n"
                      << "  --do <name:a[:b]>             apply a model action at startup\n"
                      << "  --click <x,y>                 inject a click in device pixels during capture\n"
                      << "  --capture <file.bmp>          save the canvas at the selected scale and exit\n"
                      << "  --bench <frames>              time software-rendered frames and exit\n";
            return false;
        }
        else {
            std::cerr << "Unknown option: " << argument << "\n";
            return false;
        }
    }

    return true;
}

void applyLaunchActions(ScopeModel& model, ScopeView& view, const LaunchOptions& options)
{
    if(options.layoutIndex != 0) {
        view.setDiagramSetIndex(options.layoutIndex);
    }
    if(options.page >= 0) {
        model.dispatch(freescope::UiAction::SelectPage, options.page);
    }
    if(options.menuOpen) {
        view.setMenuVisible(true);
    }
    for(const std::string& action : options.actions) {
        runScriptedAction(model, action);
    }
    view.refresh();
}

void runBenchmark(freescope::ScopeModel& model, freescope::ScopeView& view,
                  lv_display_t* display, int frames)
{
    static std::uint64_t tasks = 0;
    static std::uint64_t invalidations = 0;
    view.countDrawTasks(tasks);
    lv_display_add_event_cb(display, [](lv_event_t* event) {
        ++*static_cast<std::uint64_t*>(lv_event_get_user_data(event));
    }, LV_EVENT_INVALIDATE_AREA, &invalidations);
    benchTick = lv_tick_get();
    lv_tick_set_cb(readBenchTick);
    model.dispatch(freescope::UiAction::SelectPage, static_cast<int>(freescope::MenuPage::Vertical));
    for(const std::string_view scenario : {"busy", "menu", "idle"}) {
        view.setMenuVisible(scenario == "menu");
        if(scenario == "idle" && model.isRunning()) {
            model.dispatch(freescope::UiAction::RunStop);
        }
        view.refresh();
        benchTick += 33;
        lv_timer_ready(lv_display_get_refr_timer(display));
        lv_timer_handler();

        tasks = invalidations = 0;
        double total = 0.0;
        std::vector<double> times;
        times.reserve(static_cast<std::size_t>(frames));
        for(int frame = 0; frame < frames; ++frame) {
            benchTick += 33;
            if(scenario != "idle") {
                model.advance(0.033);
                lv_obj_invalidate(lv_screen_active());
            }
            lv_timer_ready(lv_display_get_refr_timer(display));
            const auto start = std::chrono::steady_clock::now();
            lv_timer_handler();
            const double time = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - start).count();
            total += time;
            times.push_back(time);
        }
        std::sort(times.begin(), times.end());
        lv_mem_monitor_t memory{};
        lv_mem_monitor(&memory);
        const auto p95 = static_cast<std::size_t>((frames * 95 + 99) / 100 - 1);
        std::printf("%.*s avg=%.3f ms p95=%.3f ms max=%.3f ms invalidations=%llu draw_tasks=%llu "
                    "lv_used=%zu B lv_peak=%zu B working_set=%zu B\n",
                    static_cast<int>(scenario.size()), scenario.data(), total / frames, times[p95],
                    times.back(), static_cast<unsigned long long>(invalidations),
                    static_cast<unsigned long long>(tasks), memory.total_size - memory.free_size,
                    memory.max_used, platform::processWorkingSet());
    }
}

} // namespace freescope
