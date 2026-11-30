#include "waveform_raster.hpp"

#include <algorithm>
#include <cmath>

namespace freescope::waveform {
namespace {

bool valid(Image image)
{
    return image.pixels && image.width > 0 && image.height > 0 &&
           static_cast<std::size_t>(image.height) <= image.capacity / static_cast<std::size_t>(image.width);
}

std::uint32_t composite(std::uint32_t below, std::uint32_t rgb, std::uint32_t alpha)
{
    const std::uint32_t belowAlpha = ((below >> 24) * (255U - alpha) + 127U) / 255U;
    const std::uint32_t combined = alpha + belowAlpha;
    std::uint32_t pixel = combined << 24;
    for(unsigned shift = 0; shift < 24; shift += 8) {
        const std::uint32_t fg = (rgb >> shift) & 255U;
        const std::uint32_t bg = (below >> shift) & 255U;
        pixel |= ((fg * alpha + bg * belowAlpha + combined / 2U) / combined) << shift;
    }
    return pixel;
}

} // namespace

void clear(Image image)
{
    if(valid(image)) {
        std::fill_n(image.pixels, static_cast<std::size_t>(image.width) * image.height, 0U);
    }
}

void rasterize(Image image, Sample sample, const void* context, std::uint32_t rgb, int stroke)
{
    if(!valid(image) || !sample || stroke <= 0) {
        return;
    }
    constexpr int subSamples = 4;
    const double step = 1.0 / (static_cast<double>(image.width) * subSamples);
    const double half = stroke * 0.5;
    const double lastRow = image.height - 1;
    const std::size_t stride = static_cast<std::size_t>(image.width);
    rgb &= 0x00FFFFFFU;
    double left = sample(context, 0.0);
    for(int x = 0; x < image.width; ++x) {
        double low = lastRow;
        double high = 0.0;
        bool hasSample = false;
        for(int sub = 0; sub <= subSamples; ++sub) {
            if(std::isfinite(left)) {
                const double y = std::clamp(left, 0.0, lastRow);
                low = std::min(low, y);
                high = std::max(high, y);
                hasSample = true;
            }
            if(sub != subSamples) {
                left = sample(context, (static_cast<double>(x) * subSamples + sub + 1) * step);
            }
        }
        if(!hasSample) {
            continue;
        }

        /* Each pixel occupies [row, row + 1]. Shared samples connect adjacent columns. */
        const double top = std::max(0.0, low - half);
        const double bottom = std::min(static_cast<double>(image.height), high + half);
        const int first = static_cast<int>(top);
        const int end = static_cast<int>(std::ceil(bottom));
        for(int row = first; row < end; ++row) {
            const double coverage = std::min(bottom, row + 1.0) - std::max(top, static_cast<double>(row));
            const auto alpha = static_cast<std::uint32_t>(coverage * 255.0 + 0.5);
            auto& pixel = image.pixels[static_cast<std::size_t>(row) * stride + static_cast<std::size_t>(x)];
            if(alpha == 255U || (pixel == 0 && alpha != 0)) {
                pixel = (alpha << 24) | rgb;
            }
            else if(alpha != 0) {
                pixel = composite(pixel, rgb, alpha);
            }
        }
    }
}

} // namespace freescope::waveform
