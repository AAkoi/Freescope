#include "spectrum.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace freescope::dsp {
namespace {

constexpr std::size_t kMinFft = 64;
constexpr std::size_t kMaxFft = 16384;
constexpr double kSqrtTwo = 1.4142135623730950488;

bool validSize(std::size_t n)
{
    return n >= kMinFft && n <= kMaxFft && (n & (n - 1)) == 0;
}

struct WindowCoefficients {
    std::array<double, 5> a;
    int count;
    int halfWidth;
};

WindowCoefficients coefficients(SpectrumWindow window)
{
    switch(window) {
        case SpectrumWindow::Rectangular: return {{{1.0}}, 1, 1};
        case SpectrumWindow::Hann: return {{{0.5, -0.5}}, 2, 2};
        case SpectrumWindow::Hamming: return {{{0.54, -0.46}}, 2, 2};
        case SpectrumWindow::Blackman: return {{{0.42, -0.50, 0.08}}, 3, 3};
        case SpectrumWindow::BlackmanHarris4: return {{{0.35875, -0.48829, 0.14128, -0.01168}}, 4, 4};
        case SpectrumWindow::FlatTop: return {{{0.21557895, -0.41663158, 0.277263158, -0.083578947, 0.006947368}}, 5, 5};
    }
    return {{{1.0}}, 1, 1};
}

double windowValue(const WindowCoefficients& c, double angle)
{
    if(c.count == 1) return c.a[0];
    const double cosine = std::cos(angle);
    double previous = 1.0;
    double current = cosine;
    double weight = c.a[0];
    for(int k = 1; k < c.count; ++k) {
        weight += c.a[static_cast<std::size_t>(k)] * current;
        const double next = 2.0 * cosine * current - previous;
        previous = current;
        current = next;
    }
    return weight;
}

template<class T>
bool transform(Span<T> re, Span<T> im)
{
    const auto n = re.size;
    if(!validSize(n) || im.size != n || !re.data || !im.data || re.data == im.data) return false;
    for(std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        while((j & bit) != 0) {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if(i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for(std::size_t length = 2; length <= n; length *= 2) {
        const auto half = length / 2;
        const double phase = -kTwoPi / static_cast<double>(length);
        const double dc = std::cos(phase);
        const double ds = std::sin(phase);
        double c = 1.0;
        double s = 0.0;
        for(std::size_t j = 0; j < half; ++j) {
            const T wr = static_cast<T>(c);
            const T wi = static_cast<T>(s);
            for(std::size_t i = j; i < n; i += length) {
                const auto b = i + half;
                const T r = wr * re[b] - wi * im[b];
                const T q = wr * im[b] + wi * re[b];
                re[b] = re[i] - r;
                im[b] = im[i] - q;
                re[i] += r;
                im[i] += q;
            }
            const double next = dc * c - ds * s;
            s = ds * c + dc * s;
            c = next;
        }
    }
    return true;
}

template<class T>
SpectrumView compute(Span<const std::int16_t> samples, VoltScale scale, double rate,
                     SpectrumWindow window, Span<T> re, Span<T> im, Span<float> bins)
{
    const auto n = samples.size;
    if(!validSize(n) || !samples.data || !(rate > 0.0) || !std::isfinite(rate) ||
       !std::isfinite(scale.voltsPerCode) || !std::isfinite(scale.offsetVolts) ||
       re.size < n || im.size < n || bins.size < n / 2 + 1 || !re.data || !im.data || !bins.data ||
       re.data == im.data) return {};
    const double size = static_cast<double>(n);
    const auto c = coefficients(window);
    std::int32_t sum = 0;
    for(auto q : samples) sum += q;
    const double mean = static_cast<double>(sum) / size;
    const double voltsPerQ88 = scale.voltsPerCode / kQ88One;
    for(std::size_t i = 0; i < n; ++i) {
        const double weight = windowValue(c, kTwoPi * static_cast<double>(i) / size);
        re[i] = static_cast<T>(weight * (samples[i] - mean) * voltsPerQ88);
        im[i] = T{};
    }
    if(!transform<T>({re.data, n}, {im.data, n})) return {};
    bins[0] = static_cast<float>(std::fabs(scale.fromQ88(mean)));
    for(std::size_t i = 1; i <= n / 2; ++i) {
        const double r = static_cast<double>(re[i]);
        const double q = static_cast<double>(im[i]);
        const double oneSided = i == n / 2 ? 1.0 : kSqrtTwo;
        bins[i] = static_cast<float>(oneSided * std::sqrt(r * r + q * q) / (c.a[0] * size));
    }
    return {{bins.data, n / 2 + 1}, n, rate / size, describeWindow(window, n), window};
}

bool validSpectrum(SpectrumView s)
{
    return validSize(s.fftSize) && s.bins.data && s.bins.size == s.fftSize / 2 + 1 &&
        s.binHz > 0.0 && s.window.enbwBins > 0.0 && s.window.mainLobeHalfWidth > 0;
}

double logRatio(double numerator, double denominator)
{
    if(numerator == 0.0 && denominator == 0.0) return 0.0;
    return 10.0 * std::log10(numerator / denominator);
}

double binPower(SpectrumView s, std::size_t i)
{
    const double v = s.bins[i];
    return v * v / s.window.enbwBins;
}

// Exact finite periodic cosine-window response to a complex tone at binOffset.
double response(SpectrumWindow window, double n, double binOffset)
{
    const auto c = coefficients(window);
    double real = 0.0;
    double imag = 0.0;
    for(int k = 1 - c.count; k < c.count; ++k) {
        const double f = binOffset + k;
        const double angle = kPi * f / n;
        const double center = f == 0.0 ? 1.0 : std::sin(kPi * binOffset) / (n * std::sin(angle));
        const auto j = static_cast<std::size_t>(k < 0 ? -k : k);
        const double weight = (k == 0 ? 1.0 : 0.5) * c.a[j] * center;
        real += weight * std::cos(angle);
        imag -= weight * std::sin(angle);
    }
    return std::hypot(real, imag) / c.a[0];
}

} // namespace

WindowInfo describeWindow(SpectrumWindow window, std::size_t size)
{
    if(!validSize(size)) return {};
    const auto c = coefficients(window);
    double power = c.a[0] * c.a[0];
    for(int i = 1; i < c.count; ++i) {
        const double a = c.a[static_cast<std::size_t>(i)];
        power += 0.5 * a * a;
    }
    return {c.a[0], power / (c.a[0] * c.a[0]), c.halfWidth};
}

bool fft(Span<float> real, Span<float> imag) { return transform(real, imag); }
bool fft(Span<double> real, Span<double> imag) { return transform(real, imag); }

SpectrumView computeSpectrum(Span<const std::int16_t> samples, VoltScale scale, double rate,
                             SpectrumWindow window, Span<float> re, Span<float> im, Span<float> bins)
{
    return compute(samples, scale, rate, window, re, im, bins);
}

SpectrumView computeSpectrum(Span<const std::int16_t> samples, VoltScale scale, double rate,
                             SpectrumWindow window, Span<double> re, Span<double> im, Span<float> bins)
{
    return compute(samples, scale, rate, window, re, im, bins);
}

double spectrumValue(double vrms, SpectrumUnit unit)
{
    switch(unit) {
        case SpectrumUnit::Vrms: return vrms;
        case SpectrumUnit::Dbv: return 20.0 * std::log10(vrms);
        case SpectrumUnit::Dbm50: return 20.0 * std::log10(vrms) + 10.0 * std::log10(20.0);
    }
    return std::numeric_limits<double>::quiet_NaN();
}

namespace {

SpectrumPeak peakAt(SpectrumView s, std::size_t peak)
{
    double height = s.bins[peak];
    if(!(height > 0.0) || !std::isfinite(height)) return {};
    double shift = 0.0;
    const auto offset = s.kind == SpectrumWindow::FlatTop ? 2u : 1u;
    if(peak > offset && peak + offset < s.bins.size) {
        const double left = s.bins[peak - offset];
        const double right = s.bins[peak + offset];
        const double floor = height * 1e-12;
        const double a = std::log(std::max(left, floor) / height);
        const double b = std::log(std::max(right, floor) / height);
        if(a + b < 0.0) shift = clampValue(0.5 * offset * (a - b) / (a + b), -0.5, 0.5);
        // Invert the shoulder ratio of the selected window to correct the
        // parabolic estimate's bias. This retains useful FlatTop frequency.
        const double n = static_cast<double>(s.fftSize);
        if(s.kind != SpectrumWindow::Rectangular && left > floor && right > floor) {
            double lo = -0.5;
            double hi = 0.5;
            const double ratio = right / left;
            for(int iteration = 0; iteration < 18; ++iteration) {
                const double mid = 0.5 * (lo + hi);
                if(response(s.kind, n, offset - mid) < ratio * response(s.kind, n, offset + mid)) lo = mid;
                else hi = mid;
            }
            shift = 0.5 * (lo + hi);
        }
        height /= response(s.kind, n, shift);
    }
    return {peak, shift, (static_cast<double>(peak) + shift) * s.binHz, height, true};
}

} // namespace

SpectrumPeak findSpectrumPeak(SpectrumView s)
{
    if(!validSpectrum(s)) return {};
    const auto peak = static_cast<std::size_t>(std::max_element(s.bins.begin() + 1, s.bins.end()) - s.bins.begin());
    return peakAt(s, peak);
}

SpectralMetrics spectralMetrics(SpectrumView s, unsigned highestHarmonic)
{
    SpectralMetrics metrics;
    if(!validSpectrum(s)) return metrics;
    // Ignore DC and its window lobe when selecting the fundamental.
    const auto width = static_cast<std::size_t>(s.window.mainLobeHalfWidth);
    if(width >= s.bins.size) return metrics;
    const auto peak = static_cast<std::size_t>(
        std::max_element(s.bins.begin() + width, s.bins.end()) - s.bins.begin());
    metrics.fundamental = peakAt(s, peak);
    if(!metrics.fundamental.valid) return metrics;
    const auto fundamental = metrics.fundamental;
    const double fundamentalBin = static_cast<double>(fundamental.bin) + fundamental.binOffset;
    const double n = static_cast<double>(s.fftSize);
    const double guard = static_cast<double>(width);
    std::array<double, 31> harmonics{};
    const auto count = highestHarmonic > 1 ? std::min<std::size_t>(highestHarmonic - 1, harmonics.size()) : 0;
    for(std::size_t i = 0; i < count; ++i)
        harmonics[i] = std::fabs(std::remainder(fundamentalBin * static_cast<double>(i + 2), n));
    double signal = 0.0, distortion = 0.0, noise = 0.0;
    double largestSpur = 0.0;
    for(std::size_t i = 1; i < s.bins.size; ++i) {
        const double index = static_cast<double>(i);
        const double p = binPower(s, i);
        if(i < width) continue;
        if(std::fabs(index - fundamentalBin) < guard) {
            signal += p;
            continue;
        }
        bool harmonic = false;
        for(std::size_t h = 0; h < count && !harmonic; ++h)
            harmonic = std::fabs(index - harmonics[h]) < guard;
        if(harmonic) distortion += p;
        else noise += p;
        if(s.bins[i] > 0.0f && s.bins[i] >= s.bins[i - 1] &&
           (i + 1 == s.bins.size || s.bins[i] >= s.bins[i + 1])) {
            // Integrate the spur's central lobe for an off-bin, window-independent power.
            double power = 0.0;
            const auto low = std::max(width, i >= width - 1 ? i - (width - 1) : 0);
            const auto high = std::min(s.bins.size - 1, i + width - 1);
            for(auto j = low; j <= high; ++j)
                if(std::fabs(static_cast<double>(j) - fundamentalBin) >= guard) power += binPower(s, j);
            largestSpur = std::max(largestSpur, power);
        }
    }
    if(!(signal > 0.0)) return metrics;
    metrics.snrDb = logRatio(signal, noise);
    metrics.sinadDb = logRatio(signal, noise + distortion);
    metrics.thdDb = logRatio(distortion, signal);
    metrics.sfdrDb = logRatio(signal, largestSpur);
    metrics.enob = (metrics.sinadDb - 1.76091259) / 6.02059991;
    metrics.valid = true;
    return metrics;
}

} // namespace freescope::dsp
