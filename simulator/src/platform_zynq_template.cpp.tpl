#include "platform.hpp"

#include <cstring>

/* Implement these hooks using the board support package. */
namespace bsp {
std::uint8_t* framebuffer();
std::uint32_t framebufferStride();
void cleanDataCache(const void* address, std::size_t bytes);
std::uint32_t tickMs();
double monotonicSeconds();
void sleepMs(std::uint32_t milliseconds);
bool readTouch(int& x, int& y);
int readEncoderDelta();
bool encoderButtonPressed();
std::size_t readSettings(std::uint8_t* buffer, std::size_t capacity);
bool writeSettings(const std::uint8_t* buffer, std::size_t size);
} // namespace bsp

namespace freescope::platform {
namespace {

constexpr int kMaximumWidth = 2160;
constexpr int kMaximumHeight = 1080;
constexpr int kDrawRows = 32;
alignas(64) std::uint8_t drawBuffer1[kMaximumWidth * kDrawRows * 4];
alignas(64) std::uint8_t drawBuffer2[kMaximumWidth * kDrawRows * 4];
int encoderSteps = 0;

void flush(lv_display_t* display, const lv_area_t* area, std::uint8_t* pixels)
{
    const auto width = lv_area_get_width(area);
    const auto rowBytes = static_cast<std::size_t>(width) * 4U;
    const auto sourceStride = lv_draw_buf_width_to_stride(width, LV_COLOR_FORMAT_ARGB8888);
    const auto destinationStride = bsp::framebufferStride();
    auto* destination = bsp::framebuffer() + static_cast<std::size_t>(area->y1) * destinationStride +
                        static_cast<std::size_t>(area->x1) * 4U;
    for(int y = area->y1; y <= area->y2; ++y) {
        std::memcpy(destination, pixels, rowBytes);
        bsp::cleanDataCache(destination, rowBytes);
        destination += destinationStride;
        pixels += sourceStride;
    }
    lv_display_flush_ready(display);
}

void readTouch(lv_indev_t*, lv_indev_data_t* data)
{
    int x = data->point.x;
    int y = data->point.y;
    const bool pressed = bsp::readTouch(x, y);
    data->point = {x, y};
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

void readEncoder(lv_indev_t*, lv_indev_data_t* data)
{
    encoderSteps += bsp::readEncoderDelta();
    data->state = bsp::encoderButtonPressed() ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

} // namespace

lv_display_t* createDisplay(int width, int height)
{
    if(width <= 0 || width > kMaximumWidth || height <= 0 || height > kMaximumHeight ||
       bsp::framebuffer() == nullptr || bsp::framebufferStride() < static_cast<std::uint32_t>(width) * 4U) {
        return nullptr;
    }
    auto* display = lv_display_create(width, height);
    if(display != nullptr) {
        lv_display_set_default(display);
        lv_display_set_color_format(display, LV_COLOR_FORMAT_ARGB8888);
        lv_display_set_buffers(display, drawBuffer1, drawBuffer2, sizeof(drawBuffer1),
                               LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_display_set_flush_cb(display, flush);
        lv_tick_set_cb(ticksMs);
        lv_delay_set_cb(sleepMs);
    }
    return display;
}

bool attachInput(lv_display_t* display, lv_group_t* group)
{
    auto* touch = lv_indev_create();
    auto* encoder = lv_indev_create();
    if(touch == nullptr || encoder == nullptr) {
        if(touch != nullptr) lv_indev_delete(touch);
        if(encoder != nullptr) lv_indev_delete(encoder);
        return false;
    }
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(touch, display);
    lv_indev_set_read_cb(touch, readTouch);
    lv_indev_set_type(encoder, LV_INDEV_TYPE_ENCODER);
    lv_indev_set_display(encoder, display);
    lv_indev_set_group(encoder, group);
    lv_indev_set_read_cb(encoder, readEncoder);
    return true;
}

int takeEncoderSteps()
{
    const int steps = encoderSteps;
    encoderSteps = 0;
    return steps;
}

std::uint32_t ticksMs() { return bsp::tickMs(); }
double monotonicSeconds() { return bsp::monotonicSeconds(); }
void sleepMs(std::uint32_t milliseconds) { bsp::sleepMs(milliseconds); }

std::size_t readStorage(std::uint8_t* buffer, std::size_t capacity)
{
    return bsp::readSettings(buffer, capacity);
}

bool writeStorage(const std::uint8_t* buffer, std::size_t size)
{
    return bsp::writeSettings(buffer, size);
}

bool screenshot(lv_display_t*, const char*) { return false; }

} // namespace freescope::platform
