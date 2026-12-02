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

constexpr int kSincPhases = 64;
constexpr int kSincTaps = 8;
constexpr int kSincQ14 = 16384;

struct SincLut8Q14 {
    std::int16_t taps[kSincPhases][kSincTaps]{};
    SincLut8Q14()
    {
        for(int p = 0; p < kSincPhases; ++p) {
            const double u = static_cast<double>(p) / static_cast<double>(kSincPhases);
            double w[kSincTaps]{};
            double sum = 0.0;
            for(int k = 0; k < kSincTaps; ++k) {
                const double d = u - static_cast<double>(k - 3); // taps at base-3 .. base+4
                w[k] = sinc(d) * sinc(d * 0.25);
                sum += w[k];
            }
            int intSum = 0;
            for(int k = 0; k < kSincTaps; ++k) {
                const int q = static_cast<int>(std::lround((w[k] / sum) * static_cast<double>(kSincQ14)));
                taps[p][k] = static_cast<std::int16_t>(q);
                intSum += q;
            }
            // Adjust center tap (k=3) by +/-1..2 LSB so every phase has exact unity DC gain (16384).
            taps[p][3] = static_cast<std::int16_t>(taps[p][3] + (kSincQ14 - intSum));
        }
    }
};

const SincLut8Q14& getSincLut8Q14()
{
    static const SincLut8Q14 lut{};
    return lut;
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

std::int32_t sampleSinc8Q14(const std::int16_t* samples, std::size_t count, std::int64_t posQ16)
{
    if(samples == nullptr || count == 0u ||
       static_cast<std::uint64_t>(count) > (static_cast<std::uint64_t>(INT64_MAX) >> 16)) {
        return 0;
    }
    const std::int64_t last = static_cast<std::int64_t>(count - 1u);
    if(posQ16 <= 0) return samples[0];
    if(posQ16 >= (last << 16)) return samples[count - 1u];
    const std::int64_t base = posQ16 >> 16;
    const std::uint32_t frac = static_cast<std::uint32_t>(posQ16 & 0xFFFF);
    if(frac == 0u) return samples[static_cast<std::size_t>(base)];
    // Round 16-bit fraction to nearest of 64 phases (0..64); phase 64 equals exact base+1 sample.
    const std::uint32_t phase = (frac + 512u) >> 10;
    if(phase == 0u) return samples[static_cast<std::size_t>(base)];
    if(phase >= static_cast<std::uint32_t>(kSincPhases)) {
        return samples[static_cast<std::size_t>(base + 1 <= last ? base + 1 : last)];
    }
    const std::int16_t* const coeff = getSincLut8Q14().taps[phase];
    std::int64_t acc = 0;
    if(base >= 3 && base + 4 <= last) {
        const std::int16_t* const src = samples + static_cast<std::size_t>(base - 3);
        acc = static_cast<std::int64_t>(src[0]) * coeff[0] +
              static_cast<std::int64_t>(src[1]) * coeff[1] +
              static_cast<std::int64_t>(src[2]) * coeff[2] +
              static_cast<std::int64_t>(src[3]) * coeff[3] +
              static_cast<std::int64_t>(src[4]) * coeff[4] +
              static_cast<std::int64_t>(src[5]) * coeff[5] +
              static_cast<std::int64_t>(src[6]) * coeff[6] +
              static_cast<std::int64_t>(src[7]) * coeff[7];
    } else {
        for(int k = 0; k < kSincTaps; ++k) {
            const std::int64_t idx = clampValue<std::int64_t>(base + k - 3, 0, last);
            acc += static_cast<std::int64_t>(samples[static_cast<std::size_t>(idx)]) * coeff[k];
        }
    }
    const std::int64_t rounded = acc >= 0 ? ((acc + (kSincQ14 / 2)) >> 14) : -(((-acc) + (kSincQ14 / 2)) >> 14);
    return static_cast<std::int32_t>(clampValue<std::int64_t>(rounded, -32768, 32767));
}

bool reconstructSincFastQ14(Span<const std::int16_t> samples, SampleViewport view,
                            Span<std::int16_t> pixelsOut)
{
    if(!samples.data || samples.empty() || samples.size > INT32_MAX || !pixelsOut.data ||
       !viewportValid(view, pixelsOut.size)) return false;
    (void)getSincLut8Q14();
    const double dt = (view.right - view.left) / static_cast<double>(pixelsOut.size);
    const double left = view.left + view.subSampleOffset;
    const double maxPos = static_cast<double>(samples.size - 1u);
    for(std::size_t i = 0; i < pixelsOut.size; ++i) {
        const double x = clampValue(left + (static_cast<double>(i) + 0.5) * dt, 0.0, maxPos);
        const std::int64_t posQ16 = static_cast<std::int64_t>(std::llround(x * 65536.0));
        pixelsOut[i] = static_cast<std::int16_t>(sampleSinc8Q14(samples.data, samples.size, posQ16));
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
