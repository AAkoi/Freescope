#pragma once

#include <cstddef>
#include <cstdint>

namespace freescope::waveform {

/* Contiguous, straight-alpha ARGB8888 in native little-endian pixel order. */
struct Image {
    std::uint32_t* pixels;
    std::size_t capacity;
    int width;
    int height;
};

/* Returns a row in device pixels for a normalized horizontal position. */
using Sample = double (*)(const void* context, double fraction);

void clear(Image image);
void rasterize(Image image, Sample sample, const void* context, std::uint32_t rgb, int stroke);

} // namespace freescope::waveform
