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

std::uint32_t compositePhosphor(std::uint32_t below, std::uint32_t rgb, std::uint32_t alpha)
{
    const std::uint32_t oldAlpha = below >> 24;
    if(oldAlpha == 0U) {
        /* First phosphor hit: vivid channel hue with headroom for hot-core grading. */
        const std::uint32_t hitAlpha = (alpha * 196U + 127U) / 255U;
        return (hitAlpha << 24) | rgb;
    }
    const std::uint32_t newAlpha = std::min<std::uint32_t>(255U, oldAlpha + ((alpha * 80U) >> 8));
    /* Hot-core bloom: repeated hits lift RGB smoothly toward incandescent white. */
    const std::uint32_t bloom = oldAlpha > 140U ? std::min<std::uint32_t>(160U, (oldAlpha - 140U) * 2U) : 0U;
    std::uint32_t pixel = newAlpha << 24;
    for(unsigned shift = 0; shift < 24; shift += 8) {
        const std::uint32_t fg = (rgb >> shift) & 255U;
        const std::uint32_t hot = fg + (((255U - fg) * bloom) >> 8);
        const std::uint32_t bg = (below >> shift) & 255U;
        const std::uint32_t blended = (hot * 3U + bg) >> 2;
        pixel |= std::min<std::uint32_t>(255U, blended) << shift;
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

void decay(Image image, std::uint8_t factor256)
{
    if(!valid(image)) {
        return;
    }
    const std::size_t total = static_cast<std::size_t>(image.width) * image.height;
    std::uint32_t* const pixels = image.pixels;
    for(std::size_t i = 0; i < total; ++i) {
        const std::uint32_t p = pixels[i];
        if(p == 0U) continue;
        const std::uint32_t a = ((p >> 24) * static_cast<std::uint32_t>(factor256)) >> 8;
        if(a < 10U) {
            pixels[i] = 0U;
        } else {
            pixels[i] = (a << 24) | (p & 0x00FFFFFFU);
        }
    }
}

void rasterize(Image image, Sample sample, const void* context, std::uint32_t rgb, int stroke)
{
    rasterizeStyled(image, sample, context, rgb, stroke, false, false);
}

void rasterizeStyled(Image image, Sample sample, const void* context, std::uint32_t rgb,
                     int stroke, bool dots, bool phosphorGrade)
{
    if(!valid(image) || !sample || stroke <= 0) {
        return;
    }
    const double lastRow = image.height - 1;
    const std::size_t stride = static_cast<std::size_t>(image.width);
    rgb &= 0x00FFFFFFU;

    if(dots) {
        const int radius = std::max(1, stroke / 2);
        const int xStep = std::max(2, stroke + 1);
        const double invW = image.width > 1 ? 1.0 / static_cast<double>(image.width - 1) : 0.0;
        for(int x = 0; x < image.width; x += xStep) {
            const double val = sample(context, static_cast<double>(x) * invW);
            if(!std::isfinite(val)) continue;
            const int cy = static_cast<int>(std::lround(std::clamp(val, 0.0, lastRow)));
            const int y0 = std::max(0, cy - radius);
            const int y1 = std::min(image.height - 1, cy + radius);
            const int x0 = std::max(0, x - radius + 1);
            const int x1 = std::min(image.width - 1, x + radius);
            for(int row = y0; row <= y1; ++row) {
                for(int col = x0; col <= x1; ++col) {
                    auto& pixel = image.pixels[static_cast<std::size_t>(row) * stride + static_cast<std::size_t>(col)];
                    pixel = phosphorGrade ? compositePhosphor(pixel, rgb, 255U) : (0xFF000000U | rgb);
                }
            }
        }
        return;
    }

    constexpr int subSamples = 4;
    const double step = 1.0 / (static_cast<double>(image.width) * subSamples);
    const double half = stroke * 0.5;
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
            if(alpha == 0U) continue;
            auto& pixel = image.pixels[static_cast<std::size_t>(row) * stride + static_cast<std::size_t>(x)];
            if(phosphorGrade) {
                pixel = compositePhosphor(pixel, rgb, alpha);
            }
            else if(alpha == 255U || pixel == 0) {
                pixel = (alpha << 24) | rgb;
            }
            else {
                pixel = composite(pixel, rgb, alpha);
            }
        }
    }
}

void rasterizeRange(Image image, SampleRange sampleRange, const void* context, std::uint32_t rgb,
                    int stroke, bool dots, bool phosphorGrade, std::uint8_t fillAlpha)
{
    if(!valid(image) || !sampleRange || stroke <= 0 || fillAlpha == 0U) {
        return;
    }
    const double lastRow = image.height - 1;
    const std::size_t stride = static_cast<std::size_t>(image.width);
    rgb &= 0x00FFFFFFU;

    if(dots) {
        const int radius = std::max(1, stroke / 2);
        const int xStep = std::max(2, stroke + 1);
        for(int x = 0; x < image.width; x += xStep) {
            double minR = 0.0;
            double maxR = 0.0;
            if(!sampleRange(context, x, image.width, minR, maxR) ||
               !std::isfinite(minR) || !std::isfinite(maxR)) {
                continue;
            }
            const int cy0 = static_cast<int>(std::lround(std::clamp(std::min(minR, maxR), 0.0, lastRow)));
            const int cy1 = static_cast<int>(std::lround(std::clamp(std::max(minR, maxR), 0.0, lastRow)));
            const int plotCount = (cy1 - cy0 > stroke) ? 2 : 1;
            for(int p = 0; p < plotCount; ++p) {
                const int cy = (p == 0) ? cy0 : cy1;
                const int y0 = std::max(0, cy - radius);
                const int y1 = std::min(image.height - 1, cy + radius);
                const int x0 = std::max(0, x - radius + 1);
                const int x1 = std::min(image.width - 1, x + radius);
                for(int row = y0; row <= y1; ++row) {
                    for(int col = x0; col <= x1; ++col) {
                        auto& pixel = image.pixels[static_cast<std::size_t>(row) * stride + static_cast<std::size_t>(col)];
                        pixel = phosphorGrade
                                    ? compositePhosphor(pixel, rgb, fillAlpha)
                                    : (fillAlpha == 255U || pixel == 0
                                           ? ((static_cast<std::uint32_t>(fillAlpha) << 24) | rgb)
                                           : composite(pixel, rgb, fillAlpha));
                    }
                }
            }
        }
        return;
    }

    const double half = stroke * 0.5;
    bool hasPrev = false;
    double prevLow = 0.0;
    double prevHigh = 0.0;
    for(int x = 0; x < image.width; ++x) {
        double minR = 0.0;
        double maxR = 0.0;
        if(!sampleRange(context, x, image.width, minR, maxR) ||
           !std::isfinite(minR) || !std::isfinite(maxR)) {
            hasPrev = false;
            continue;
        }
        const double curLow = std::clamp(std::min(minR, maxR), 0.0, lastRow);
        const double curHigh = std::clamp(std::max(minR, maxR), 0.0, lastRow);
        double low = curLow;
        double high = curHigh;
        if(hasPrev) {
            if(curLow > prevHigh) low = prevHigh;
            else if(curHigh < prevLow) high = prevLow;
        }
        prevLow = curLow;
        prevHigh = curHigh;
        hasPrev = true;

        const double top = std::max(0.0, low - half);
        const double bottom = std::min(static_cast<double>(image.height), high + half);
        const int first = static_cast<int>(top);
        const int end = static_cast<int>(std::ceil(bottom));
        for(int row = first; row < end; ++row) {
            const double coverage = std::min(bottom, row + 1.0) - std::max(top, static_cast<double>(row));
            const auto alpha = static_cast<std::uint32_t>(coverage * static_cast<double>(fillAlpha) + 0.5);
            if(alpha == 0U) continue;
            auto& pixel = image.pixels[static_cast<std::size_t>(row) * stride + static_cast<std::size_t>(x)];
            if(phosphorGrade) {
                pixel = compositePhosphor(pixel, rgb, alpha);
            }
            else if(alpha == 255U || pixel == 0) {
                pixel = (alpha << 24) | rgb;
            }
            else {
                pixel = composite(pixel, rgb, alpha);
            }
        }
    }
}

} // namespace freescope::waveform
