#define SDL_MAIN_HANDLED

#include "platform_pc.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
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

int wheelWatcher(void*, SDL_Event* event)
{
    if(event->type == SDL_MOUSEWHEEL) {
        g_wheelSteps += event->wheel.y;
        g_wheelShift = (SDL_GetModState() & KMOD_SHIFT) != 0;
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

constexpr char settingsFile[] = "freescope-settings.bin";

} // namespace

bool takeEncoderShiftHeld()
{
    return g_wheelShift;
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
    auto* file = std::fopen(settingsFile, "rb");
    if(file == nullptr) {
        return 0;
    }
    const auto count = std::fread(buffer, 1, capacity, file);
    const bool complete = std::fgetc(file) == EOF && std::feof(file) && !std::ferror(file);
    std::fclose(file);
    return complete ? count : 0;
}

bool writeStorage(const std::uint8_t* buffer, std::size_t size)
{
    if(buffer == nullptr || size == 0) {
        return false;
    }
    const char* temp = "freescope-settings.bin.tmp";
    auto* file = std::fopen(temp, "wb");
    if(file == nullptr) {
        return false;
    }
    const bool written = std::fwrite(buffer, 1, size, file) == size;
    const bool closed = std::fclose(file) == 0;
    if(written && closed) {
#ifdef _WIN32
        if(MoveFileExA(temp, settingsFile, MOVEFILE_REPLACE_EXISTING)) {
#else
        if(std::rename(temp, settingsFile) == 0) {
#endif
            return true;
        }
    }
    std::remove(temp);
    return false;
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
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(pitch) * height);
    if(SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_RGBA32, pixels.data(), pitch) != 0) {
        std::cerr << "Unable to read the native SDL canvas: " << SDL_GetError() << "\n";
        return false;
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
