#define SDL_MAIN_HANDLED

#include "platform_pc.hpp"

#include "pc_storage_host.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include <SDL.h>
#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#include <psapi.h>
#endif
#include "src/drivers/sdl/lv_sdl_keyboard.h"
#include "src/drivers/sdl/lv_sdl_mouse.h"
#include "src/drivers/sdl/lv_sdl_window.h"

namespace freescope::platform {
namespace {

int g_wheelSteps = 0;
bool g_wheelShift = false;
int g_wheelX = 0;
int g_wheelY = 0;

int wheelWatcher(void*, SDL_Event* event)
{
    if(event->type == SDL_MOUSEWHEEL) {
        g_wheelSteps += event->wheel.y;
        g_wheelShift = (SDL_GetModState() & KMOD_SHIFT) != 0;
        SDL_GetMouseState(&g_wheelX, &g_wheelY);
    }
    return 0;
}

void placeDesktopWindow()
{
#ifdef _WIN32
    const HWND window = FindWindowW(nullptr, L"Freescope Oscilloscope Simulator");
    if(window != nullptr) {
        const BOOL useDarkCaption = TRUE;
        const COLORREF captionColor = RGB(21, 26, 31);
        const COLORREF captionTextColor = RGB(237, 243, 246);
        DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE,
                              &useDarkCaption, sizeof(useDarkCaption));
        DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR,
                              &captionColor, sizeof(captionColor));
        DwmSetWindowAttribute(window, DWMWA_TEXT_COLOR,
                              &captionTextColor, sizeof(captionTextColor));
        SetWindowPos(window, HWND_TOP, 24, 24, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    }
#endif
}

bool endsWithPngCi(const char* path)
{
    if(path == nullptr) return false;
    const std::size_t n = std::strlen(path);
    if(n < 4U) return false;
    const char* ext = path + (n - 4U);
    return ext[0] == '.' &&
           (ext[1] == 'p' || ext[1] == 'P') &&
           (ext[2] == 'n' || ext[2] == 'N') &&
           (ext[3] == 'g' || ext[3] == 'G');
}

bool rgba32ToRgb565(const std::vector<std::uint8_t>& rgba, int width, int height,
                    std::vector<std::uint16_t>& outRgb565)
{
    if(width <= 0 || height <= 0) return false;
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    if(rgba.size() < count * 4U) return false;
    outRgb565.resize(count);
    for(std::size_t i = 0; i < count; ++i) {
        const std::uint16_t r = static_cast<std::uint16_t>(rgba[i * 4U + 0U] >> 3U);
        const std::uint16_t g = static_cast<std::uint16_t>(rgba[i * 4U + 1U] >> 2U);
        const std::uint16_t b = static_cast<std::uint16_t>(rgba[i * 4U + 2U] >> 3U);
        outRgb565[i] = static_cast<std::uint16_t>((r << 11U) | (g << 5U) | b);
    }
    return true;
}

} // namespace

storage::sim::PcStorageHost& storageHost()
{
    static storage::sim::PcStorageHost host;
    if(!host.isOpen()) {
        storage::sim::PcStorageConfig cfg;
        if(const char* mb = std::getenv("FREESCOPE_FLASH_MB"); mb != nullptr) {
            const int parsed = std::atoi(mb);
            if(parsed == 64) cfg.flashSizeBytes = 64ULL * 1024ULL * 1024ULL;
        }
        if(const char* img = std::getenv("FREESCOPE_FLASH_IMG"); img != nullptr && img[0] != '\0') {
            cfg.flashImagePath = img;
        }
        if(const char* sd = std::getenv("FREESCOPE_SD_DIR"); sd != nullptr && sd[0] != '\0') {
            cfg.sdRootDir = sd;
        }
        if(const char* font = std::getenv("FREESCOPE_FONT_PATH"); font != nullptr && font[0] != '\0') {
            cfg.fontPath = font;
        } else {
            std::error_code ec;
            const char* candidates[] = {
                "gb2312.fsfn",
                "storage/build-phase4/gb2312.fsfn",
                "C:/Windows/Fonts/simhei.ttf",
            };
            for(const char* c : candidates) {
                if(std::filesystem::is_regular_file(c, ec)) {
                    cfg.fontPath = c;
                    break;
                }
            }
        }
        (void)host.open(cfg);
    }
    return host;
}

bool captureDisplayRgb565(lv_display_t* display, std::uint32_t& outW, std::uint32_t& outH,
                          std::vector<std::uint16_t>& outRgb565)
{
    outW = 0U;
    outH = 0U;
    outRgb565.clear();
    SDL_Renderer* renderer = static_cast<SDL_Renderer*>(lv_sdl_window_get_renderer(display));
    if(renderer == nullptr) return false;
    const int width = lv_display_get_horizontal_resolution(display);
    const int height = lv_display_get_vertical_resolution(display);
    if(width <= 0 || height <= 0) return false;
    const int pitch = width * 4;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(pitch) * static_cast<std::size_t>(height));
    if(SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_RGBA32, pixels.data(), pitch) != 0) {
        return false;
    }
    if(!rgba32ToRgb565(pixels, width, height, outRgb565)) return false;
    outW = static_cast<std::uint32_t>(width);
    outH = static_cast<std::uint32_t>(height);
    return true;
}

bool takeEncoderShiftHeld()
{
    return g_wheelShift;
}

void getLastWheelPointer(int& x, int& y)
{
    x = g_wheelX;
    y = g_wheelY;
}

bool initialize(bool softwareRenderer)
{
    SDL_SetMainReady();
    if(softwareRenderer) {
        SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, "software", SDL_HINT_OVERRIDE);
    }
#ifdef _WIN32
    SetProcessDPIAware();
#endif
    if(SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        std::cerr << "Unable to initialize SDL video: " << SDL_GetError() << '\n';
        return false;
    }
    SDL_AddEventWatch(wheelWatcher, nullptr);
    return true;
}

double fitWindowScale(int designWidth, int designHeight)
{
    SDL_Rect usableBounds{};
    if(SDL_GetDisplayUsableBounds(0, &usableBounds) != 0) {
        SDL_DisplayMode mode{};
        if(SDL_GetCurrentDisplayMode(0, &mode) != 0) {
            return 0.5;
        }
        usableBounds.w = mode.w;
        usableBounds.h = mode.h;
    }

    const double widthFit = static_cast<double>(usableBounds.w - 48) / designWidth;
    const double heightFit = static_cast<double>(usableBounds.h - 96) / designHeight;
    return std::clamp(std::floor(std::min(widthFit, heightFit) * 16.0) / 16.0, 0.4, 1.0);
}

lv_display_t* createDisplay(int width, int height)
{
    lv_display_t* display = lv_sdl_window_create(width, height);
    if(display == nullptr || lv_sdl_window_get_renderer(display) == nullptr) {
        std::cerr << "Unable to create the LVGL desktop display: " << SDL_GetError() << '\n';
        return nullptr;
    }

    lv_sdl_window_set_title(display, "Freescope Oscilloscope Simulator");
    lv_sdl_window_set_resizeable(display, false);
    lv_display_set_default(display);
    lv_tick_set_cb(ticksMs);
    placeDesktopWindow();
    return display;
}

bool attachInput(lv_display_t* display, lv_group_t* group)
{
    lv_indev_t* mouse = lv_sdl_mouse_create();
    lv_indev_t* keyboard = lv_sdl_keyboard_create();
    if(mouse == nullptr || keyboard == nullptr) {
        if(mouse != nullptr) lv_indev_delete(mouse);
        if(keyboard != nullptr) lv_indev_delete(keyboard);
        return false;
    }
    lv_indev_set_display(mouse, display);
    lv_indev_set_group(mouse, group);
    lv_indev_set_display(keyboard, display);
    lv_indev_set_group(keyboard, group);
    return true;
}

int takeEncoderSteps()
{
    const int steps = g_wheelSteps;
    g_wheelSteps = 0;
    return steps;
}

std::uint32_t ticksMs()
{
    return SDL_GetTicks();
}

double monotonicSeconds()
{
    using Clock = std::chrono::steady_clock;
    static const auto start = Clock::now();
    return std::chrono::duration<double>(Clock::now() - start).count();
}

void sleepMs(std::uint32_t milliseconds)
{
    SDL_Delay(milliseconds);
}

std::size_t readStorage(std::uint8_t* buffer, std::size_t capacity)
{
    if(buffer == nullptr || capacity == 0) {
        return 0;
    }
    auto& host = storageHost();
    if(!host.isOpen()) return 0;
    return host.service().loadSettings(buffer, capacity);
}

bool writeStorage(const std::uint8_t* buffer, std::size_t size)
{
    if(buffer == nullptr || size == 0) {
        return false;
    }
    auto& host = storageHost();
    if(!host.isOpen()) return false;
    return host.service().saveSettings(buffer, size);
}

/* Pushes a synthetic mouse press and release through SDL so --capture can
 * exercise the real input path (used for UI regression shots). */
void injectClick(lv_display_t* display, int x, int y)
{
    SDL_Renderer* renderer = static_cast<SDL_Renderer*>(lv_sdl_window_get_renderer(display));
    SDL_Window* window = renderer != nullptr ? SDL_RenderGetWindow(renderer) : nullptr;
    const Uint32 windowId = window != nullptr ? SDL_GetWindowID(window) : 0;
    SDL_Event event{};
    event.type = SDL_MOUSEMOTION;
    event.motion.windowID = windowId;
    event.motion.x = x;
    event.motion.y = y;
    SDL_PushEvent(&event);
    lv_timer_handler();
    event.type = SDL_MOUSEBUTTONDOWN;
    event.button.windowID = windowId;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.state = SDL_PRESSED;
    event.button.x = x;
    event.button.y = y;
    SDL_PushEvent(&event);
    lv_timer_handler();
    SDL_Delay(40);
    lv_timer_handler();
    event.type = SDL_MOUSEBUTTONUP;
    event.button.state = SDL_RELEASED;
    SDL_PushEvent(&event);
    lv_timer_handler();
    SDL_Delay(40);
    lv_timer_handler();
}

bool screenshot(lv_display_t* display, const char* path)
{
    SDL_Renderer* renderer = static_cast<SDL_Renderer*>(lv_sdl_window_get_renderer(display));
    if(renderer == nullptr) {
        std::cerr << "Unable to access the SDL renderer for capture.\n";
        return false;
    }

    const int width = lv_display_get_horizontal_resolution(display);
    const int height = lv_display_get_vertical_resolution(display);
    const int pitch = width * 4;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(pitch) * static_cast<std::size_t>(height));
    if(SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_RGBA32, pixels.data(), pitch) != 0) {
        std::cerr << "Unable to read the native SDL canvas: " << SDL_GetError() << "\n";
        return false;
    }

    if(endsWithPngCi(path)) {
        std::vector<std::uint16_t> rgb565;
        if(!rgba32ToRgb565(pixels, width, height, rgb565)) return false;
        struct RowCtx { const std::uint16_t* px; int w; } rctx{rgb565.data(), width};
        auto readRow = [](void* c, std::uint32_t y, std::uint16_t* dst) -> bool {
            const auto* rc = static_cast<const RowCtx*>(c);
            std::memcpy(dst, rc->px + static_cast<std::size_t>(y) * static_cast<std::size_t>(rc->w),
                        static_cast<std::size_t>(rc->w) * sizeof(std::uint16_t));
            return true;
        };
        std::ofstream out(path, std::ios::binary);
        if(!out) return false;
        auto writeSink = [](void* c, const std::uint8_t* data, std::size_t len) -> bool {
            auto* ofs = static_cast<std::ofstream*>(c);
            ofs->write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
            return static_cast<bool>(*ofs);
        };
        auto ws = std::make_unique<storage::PngEncoderWorkspace>();
        const auto enc = storage::encodeRgb565ToPng(
            static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
            {&rctx, readRow}, {&out, writeSink}, *ws, nullptr);
        return enc.ok && static_cast<bool>(out.flush());
    }

    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormatFrom(
        pixels.data(), width, height, 32, pitch, SDL_PIXELFORMAT_RGBA32);
    if(surface == nullptr) {
        std::cerr << "Unable to create the capture surface: " << SDL_GetError() << "\n";
        return false;
    }

    const bool saved = SDL_SaveBMP(surface, path) == 0;
    if(!saved) {
        std::cerr << "Unable to save capture: " << SDL_GetError() << "\n";
    }
    SDL_FreeSurface(surface);
    return saved;
}

std::size_t processWorkingSet()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS processMemory{};
    if(GetProcessMemoryInfo(GetCurrentProcess(), &processMemory, sizeof(processMemory))) {
        return processMemory.WorkingSetSize;
    }
#endif
    return 0;
}

} // namespace freescope::platform
