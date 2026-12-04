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
/* Computes [minRow, maxRow] in device pixels for column [0, width). Returns false to skip column. */
using SampleRange = bool (*)(const void* context, int col, int width, double& minRow, double& maxRow);

void clear(Image image);
void decay(Image image, std::uint8_t factor256);
void rasterize(Image image, Sample sample, const void* context, std::uint32_t rgb, int stroke);
void rasterizeStyled(Image image, Sample sample, const void* context, std::uint32_t rgb,
                     int stroke, bool dots, bool phosphorGrade);
void rasterizeRange(Image image, SampleRange sampleRange, const void* context, std::uint32_t rgb,
                    int stroke, bool dots, bool phosphorGrade, std::uint8_t fillAlpha = 255U);

} // namespace freescope::waveform
