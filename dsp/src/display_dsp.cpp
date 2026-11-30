#include "display_dsp.hpp"

#include <algorithm>
#include <cmath>

namespace freescope::dsp {
namespace {

bool viewportValid(SampleViewport v, std::size_t columns)
{
    return columns > 0 && v.right > v.left && std::isfinite(v.right - v.left) &&
        std::isfinite(v.left + v.subSampleOffset) && std::isfinite(v.right + v.subSampleOffset);
}

double sinc(double x)
{
    return x == 0.0 ? 1.0 : std::sin(kPi * x) / (kPi * x);
}

} // namespace

bool decimateMinMax(Span<const std::int16_t> minimum, Span<const std::int16_t> maximum,
                    SampleViewport view, Span<DisplayColumn> columns)
{
    if(!minimum.data || minimum.empty() || !columns.data || !viewportValid(view, columns.size) ||
       (!maximum.empty() && (!maximum.data || maximum.size != minimum.size))) return false;
    for(auto& col : columns) col = {};
    const double left = view.left + view.subSampleOffset;
    const double right = view.right + view.subSampleOffset;
    const auto begin = static_cast<std::size_t>(clampValue(std::ceil(left), 0.0, static_cast<double>(minimum.size)));
    const auto end = static_cast<std::size_t>(clampValue(std::ceil(right), 0.0, static_cast<double>(minimum.size)));
    const double pixelsPerSample = static_cast<double>(columns.size) / (view.right - view.left);
    for(auto index = begin; index < end; ++index) {
        const double pixel = (static_cast<double>(index) - left) * pixelsPerSample;
        const auto i = static_cast<std::size_t>(clampValue(pixel, 0.0, static_cast<double>(columns.size - 1)));
        const auto lo = minimum[index];
        const auto hi = maximum.empty() ? lo : maximum[index];
        auto& col = columns[i];
        if(col.valid) {
            col.min = std::min(col.min, lo);
            col.max = std::max(col.max, hi);
        }
        else col = {lo, hi, true};
    }
    return true;
}

bool reconstructSinc(Span<const std::int16_t> samples, SampleViewport view, Span<float> pixels,
                      unsigned taps, SincWindow window)
{
    if(!samples.data || samples.empty() || samples.size > INT32_MAX || !pixels.data ||
       !viewportValid(view, pixels.size) || taps < 2 || taps > 64 || taps % 2 != 0) return false;
    const auto last = static_cast<SampleIndex>(samples.size - 1);
    const auto radius = static_cast<SampleIndex>(taps / 2);
    const double dt = (view.right - view.left) / static_cast<double>(pixels.size);
    const double left = view.left + view.subSampleOffset;
    for(std::size_t i = 0; i < pixels.size; ++i) {
        const double x = clampValue(left + (static_cast<double>(i) + 0.5) * dt, 0.0, static_cast<double>(last));
        const auto base = static_cast<SampleIndex>(std::floor(x));
        if(x == static_cast<double>(base)) {
            pixels[i] = static_cast<float>(samples[static_cast<std::size_t>(base)]);
            continue;
        }
        double sum = 0.0, weight = 0.0;
        for(SampleIndex j = base - radius + 1; j <= base + radius; ++j) {
            const double distance = x - static_cast<double>(j);
            const double u = distance / static_cast<double>(radius);
            const double taper = window == SincWindow::Lanczos ? sinc(u) :
                0.42 + 0.5 * std::cos(kPi * u) + 0.08 * std::cos(kTwoPi * u);
            const double w = sinc(distance) * taper;
            sum += w * samples[static_cast<std::size_t>(clampValue<SampleIndex>(j, 0, last))];
            weight += w;
        }
        pixels[i] = static_cast<float>(sum / weight);
    }
    return true;
}

bool addPersistenceHit(Span<std::uint16_t> hits, std::size_t index, std::uint16_t amount)
{
    if(!hits.data || index >= hits.size) return false;
    hits[index] = static_cast<std::uint16_t>(std::min<std::uint32_t>(
        UINT16_MAX, static_cast<std::uint32_t>(hits[index]) + amount));
    return true;
}

void decayPersistence(Span<std::uint16_t> hits, std::uint32_t retentionQ16)
{
    if(!hits.data || retentionQ16 >= 65536u) return;
    for(auto& hit : hits) hit = static_cast<std::uint16_t>((hit * retentionQ16) >> 16);
}

} // namespace freescope::dsp
