#include "waveform_raster.hpp"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>

using namespace freescope::waveform;

int main()
{
    constexpr int width = 32;
    constexpr int height = 24;
    constexpr std::uint32_t ink = 0x00FFEB00U;
    constexpr std::uint32_t bright = 0xFF000000U | ink;
    constexpr std::uint32_t guard = 0x12345678U;
    std::array<std::uint32_t, width * height + 2> pixels{};
    pixels.front() = pixels.back() = guard;
    Image image{pixels.data() + 1, width * height, width, height};
    const auto at = [&](int x, int y) { return image.pixels[y * width + x]; };

    rasterize(image, nullptr, nullptr, ink, 2);
    rasterize(image, [](const void*, double) { return std::numeric_limits<double>::quiet_NaN(); },
              nullptr, ink, 2);
    clear({nullptr, 0, 0, 0});
    rasterize({nullptr, 0, 0, 0}, nullptr, nullptr, ink, 2);
    for(std::size_t i = 0; i < image.capacity; ++i) assert(image.pixels[i] == 0);

    rasterize(image, [](const void*, double) { return 12.0; }, nullptr, ink, 2);
    for(int x = 0; x < width; ++x) {
        assert(at(x, 10) == 0 && at(x, 11) == bright && at(x, 12) == bright && at(x, 13) == 0);
    }
    clear(image);
    rasterize(image, [](const void*, double f) { return 12.0 + 5.5 * std::sin(f * 6.283185307179586); },
              nullptr, ink, 2);
    assert(at(8, 17) == bright && at(24, 6) == bright);
    assert(at(8, 18) >> 24 > 0 && at(8, 18) >> 24 < 255);

    clear(image);
    rasterize(image, [](const void*, double f) { return f >= 13.1 / width && f < 14.1 / width ? 5.0 : 18.0; },
              nullptr, ink, 2);
    assert(at(13, 5) == bright && at(13, 12) == bright && at(13, 17) == bright);
    assert(at(12, 12) == 0 && at(15, 12) == 0);

    clear(image);
    rasterize(image, [](const void*, double f) { return f < 0.5 ? -100.0 : 100.0; }, nullptr, ink, 2);
    assert(at(0, 0) == bright && at(width - 1, height - 1) == bright);
    assert(at(0, height - 1) == 0 && at(width - 1, 0) == 0);
    const Image shortBuffer{image.pixels, image.capacity - 1, width, height};
    const auto before = pixels;
    clear(shortBuffer);
    rasterize(shortBuffer, [](const void*, double) { return 4.0; }, nullptr, ink, 2);
    assert(pixels == before);
    assert(pixels.front() == guard && pixels.back() == guard);
    std::puts("Render tests passed");
}
