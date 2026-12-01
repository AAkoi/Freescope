#include "c4_port.hpp"

#include "c4_results.h"

#if defined(FREESCOPE_HOST)
#include <chrono>
#include <cstdlib>
#else
extern "C" {
#include "FreeRTOS.h"
#include "task.h"
}
#endif

extern "C" {
#include "cache.h"
#include "timer.h"
}

#include <algorithm>
#include <cstdint>
#include <new>

namespace freescope::c4 {
namespace {

constexpr std::uint32_t kWidth = FREESCOPE_C4_WIDTH;
constexpr std::uint32_t kHeight = FREESCOPE_C4_HEIGHT;
constexpr std::uint32_t kBytesPerPixel = sizeof(std::uint16_t);
constexpr std::uint32_t kStrideBytes = kWidth * kBytesPerPixel;
constexpr std::uint32_t kFrameBytes = FREESCOPE_C4_FRAMEBUFFER_BYTES;

lv_display_t* active_display;
std::uint16_t* active_framebuffer;
std::uint32_t tick_ms;
FlushStats flush_stats;
bool partial_mode;
bool allocation_tracking;
std::uint32_t tracked_allocations;
FreescopeCacheRange flush_ranges[kHeight];

#if defined(FREESCOPE_HOST)
using Clock = std::chrono::steady_clock;
const auto host_start = Clock::now();
#endif

std::uint32_t lvglTickCallback()
{
    return tick_ms;
}

std::uint64_t readCycles()
{
#if defined(FREESCOPE_HOST)
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - host_start);
    return static_cast<std::uint64_t>(elapsed.count());
#else
    return freescope_timer_cycles();
#endif
}

void flushCallback(lv_display_t* display, const lv_area_t* area, std::uint8_t* pixels)
{
    const int width = lv_area_get_width(area);
    const int height = lv_area_get_height(area);
    const std::uint64_t copy_start = readCycles();
    std::size_t range_count = 0;
    if(partial_mode) {
        auto* source = reinterpret_cast<std::uint16_t*>(pixels);
        for(int row = 0; row < height; ++row) {
            auto* destination = active_framebuffer +
                static_cast<std::size_t>(area->y1 + row) * kWidth +
                static_cast<std::size_t>(area->x1);
            const auto* source_row = source + static_cast<std::size_t>(row) * width;
            std::copy_n(source_row, width, destination);
            flush_ranges[range_count++] = {destination,
                static_cast<std::size_t>(width) * sizeof(std::uint16_t)};
        }
    }
    else {
        for(int row = 0; row < height; ++row) {
            auto* destination = active_framebuffer +
                static_cast<std::size_t>(area->y1 + row) * kWidth +
                static_cast<std::size_t>(area->x1);
            flush_ranges[range_count++] = {destination,
                static_cast<std::size_t>(width) * sizeof(std::uint16_t)};
        }
    }
    const std::uint64_t copy_end = readCycles();
    flush_stats.flush_copy_cycles += copy_end - copy_start;
    const std::uint64_t clean_start = readCycles();
    if(range_count != 0) {
        freescope_cache_clean_ranges(flush_ranges, range_count);
    }
    const std::uint64_t end = readCycles();
    ++flush_stats.flush_calls;
    flush_stats.dirty_pixels += static_cast<std::uint64_t>(width) * height;
    flush_stats.flush_clean_cycles += end - clean_start;
    for(std::size_t index = 0; index < range_count; ++index) {
        const auto start_address = reinterpret_cast<std::uintptr_t>(flush_ranges[index].address) &
                                   ~std::uintptr_t{31};
        const auto end_address = (reinterpret_cast<std::uintptr_t>(flush_ranges[index].address) +
                                  flush_ranges[index].size + 31U) & ~std::uintptr_t{31};
        flush_stats.cache_lines += (end_address - start_address) / 32U;
    }
    lv_display_flush_ready(display);
}

} // namespace

void initializeDisplay(std::uint16_t* framebuffer, bool partial)
{
    active_framebuffer = framebuffer;
    partial_mode = partial;
    lv_init();
    lv_tick_set_cb(lvglTickCallback);
    active_display = lv_display_create(static_cast<std::int32_t>(kWidth),
                                       static_cast<std::int32_t>(kHeight));
    lv_display_set_color_format(active_display, LV_COLOR_FORMAT_RGB565);
    if(partial_mode) {
        static std::uint16_t draw_buffer_a[kWidth * 64U] __attribute__((aligned(64)));
        static std::uint16_t draw_buffer_b[kWidth * 64U] __attribute__((aligned(64)));
        lv_display_set_buffers(active_display, draw_buffer_a, draw_buffer_b,
                               sizeof(draw_buffer_a), LV_DISPLAY_RENDER_MODE_PARTIAL);
    }
    else {
        lv_display_set_buffers(active_display, framebuffer, nullptr, kFrameBytes,
                               LV_DISPLAY_RENDER_MODE_DIRECT);
    }
    lv_display_set_flush_cb(active_display, flushCallback);
}

void runLvglTimers()
{
    (void)lv_timer_handler();
}

void advanceTicks(std::uint32_t milliseconds)
{
    tick_ms += milliseconds;
}

std::uint32_t tickMilliseconds()
{
    return tick_ms;
}

std::uint64_t timerCycles()
{
    return readCycles();
}

std::uint32_t timerFrequencyHz()
{
#if defined(FREESCOPE_HOST)
    return 1000000000U;
#else
    return freescope_timer_hz();
#endif
}

void resetFlushStats()
{
    flush_stats = {};
}

FlushStats flushStats()
{
    return flush_stats;
}

void beginAllocationTracking()
{
    tracked_allocations = 0;
    allocation_tracking = true;
}

void endAllocationTracking()
{
    allocation_tracking = false;
}

std::uint32_t allocationCount()
{
    return tracked_allocations;
}

} // namespace freescope::c4

#if defined(FREESCOPE_HOST)
extern "C" void freescope_timer_init(void) {}
extern "C" void freescope_timer_stop(void) {}
extern "C" std::uint64_t freescope_timer_cycles(void)
{
    return freescope::c4::timerCycles();
}
extern "C" std::uint32_t freescope_timer_hz(void)
{
    return 1000000000U;
}
extern "C" void freescope_cache_enable(void) {}
extern "C" void freescope_cache_clean_range(const void*, std::size_t) {}
extern "C" void freescope_cache_clean_ranges(const FreescopeCacheRange*, std::size_t) {}
extern "C" void freescope_cache_invalidate_range(const void*, std::size_t) {}
extern "C" void freescope_cache_disable(void) {}
#else
extern "C" {
using C4InitFunction = void (*)(void);
extern C4InitFunction __preinit_array_start[];
extern C4InitFunction __preinit_array_end[];
extern C4InitFunction __init_array_start[];
extern C4InitFunction __init_array_end[];
void _init(void);

void __libc_init_array(void)
{
    volatile std::uint32_t* marker = reinterpret_cast<volatile std::uint32_t*>(0x00020030u);
    std::uint32_t index = 0;
    for(C4InitFunction* function = __preinit_array_start;
        function != __preinit_array_end; ++function) {
        *marker = 0xc4100000u | index++;
        (*function)();
    }
    _init();
    for(C4InitFunction* function = __init_array_start;
        function != __init_array_end; ++function) {
        *marker = 0xc4200000u | index++;
        (*function)();
    }
}
}
#endif

void* operator new(std::size_t size)
{
#if defined(FREESCOPE_HOST)
    void* result = std::malloc(size);
#else
    void* result = pvPortMalloc(size);
#endif
    if(result == nullptr) {
        for(;;) {
#if !defined(FREESCOPE_HOST)
            __asm__ volatile("wfe");
#endif
        }
    }
    if(freescope::c4::allocation_tracking) {
        ++freescope::c4::tracked_allocations;
    }
    return result;
}

void* operator new[](std::size_t size)
{
    return ::operator new(size);
}

void operator delete(void* pointer) noexcept
{
#if defined(FREESCOPE_HOST)
    std::free(pointer);
#else
    if(pointer != nullptr) vPortFree(pointer);
#endif
}

void operator delete[](void* pointer) noexcept
{
    ::operator delete(pointer);
}

void operator delete(void* pointer, std::size_t) noexcept
{
    ::operator delete(pointer);
}

void operator delete[](void* pointer, std::size_t) noexcept
{
    ::operator delete(pointer);
}
