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
constexpr double kKaiserBeta = 8.0;

double besselI0(double x)
{
    const double quarterX2 = 0.25 * x * x;
    double sum = 1.0;
    double term = 1.0;
    for(int k = 1; k <= 28; ++k) {
        term *= quarterX2 / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if(term <= sum * 1e-16) break;
    }
    return sum;
}

double kaiserSample(std::size_t idx, std::size_t n, double invI0Beta)
{
    // Periodic Kaiser window matching scipy.signal.windows.kaiser(N, beta=8.0, sym=False).
    const double u = (2.0 * static_cast<double>(idx)) / static_cast<double>(n) - 1.0;
    const double arg = std::max(0.0, 1.0 - u * u);
    return besselI0(kKaiserBeta * std::sqrt(arg)) * invI0Beta;
}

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
        case SpectrumWindow::Kaiser: return {{{1.0}}, 0, 4};
    }
    return {{{1.0}}, 1, 1};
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
       !(scale.voltsPerCode > 0.0) || !std::isfinite(scale.voltsPerCode) || !std::isfinite(scale.offsetVolts) ||
       re.size < n || im.size < n || bins.size < n / 2 + 1 || !re.data || !im.data || !bins.data ||
       re.data == im.data) return {};
    const double loV = scale.fromQ88(-32768.0);
    const double hiV = scale.fromQ88(32767.0);
    if(!std::isfinite(loV) || !std::isfinite(hiV) || !std::isfinite(hiV - loV) ||
       !std::isfinite(loV * loV) || !std::isfinite(hiV * hiV)) return {};
    const double size = static_cast<double>(n);
    const auto c = coefficients(window);
    std::int32_t sum = 0;
    for(auto q : samples) sum += q;
    const double mean = static_cast<double>(sum) / size;
    const double voltsPerQ88 = scale.voltsPerCode / kQ88One;

    // Packed real-input FFT: pack even/odd samples into a length-N/2 complex sequence
    // z[k] = x[2k] + j * x[2k + 1], run an N/2-point FFT (~2x faster), then unpack
    // positive frequencies X[0..N/2].
    const std::size_t half = n / 2;
    const double angleStep = kTwoPi / size;
    const double cosStep = std::cos(angleStep);
    const double sinStep = std::sin(angleStep);
    const double invI0Beta = window == SpectrumWindow::Kaiser ? (1.0 / besselI0(kKaiserBeta)) : 0.0;
    double cw = 1.0;
    double sw = 0.0;
    double sumW = 0.0;
    double sumW2 = 0.0;
    for(std::size_t k = 0; k < half; ++k) {
        double wEven = 1.0;
        double wOdd = 1.0;
        if(window == SpectrumWindow::Kaiser) {
            wEven = kaiserSample(2 * k, n, invI0Beta);
            wOdd = kaiserSample(2 * k + 1, n, invI0Beta);
            sumW += wEven + wOdd;
            sumW2 += wEven * wEven + wOdd * wOdd;
        } else {
            // Compute window at 2k using current cosine cw, then advance by 1 step for 2k+1.
            auto evalWin = [&](double cosVal) {
                if(c.count == 1) return c.a[0];
                double prev = 1.0;
                double curr = cosVal;
                double w = c.a[0];
                for(int t = 1; t < c.count; ++t) {
                    w += c.a[static_cast<std::size_t>(t)] * curr;
                    const double nxt = 2.0 * cosVal * curr - prev;
                    prev = curr;
                    curr = nxt;
                }
                return w;
            };
            wEven = evalWin(cw);
            const double cw1 = cw * cosStep - sw * sinStep;
            const double sw1 = sw * cosStep + cw * sinStep;
            wOdd = evalWin(cw1);
            cw = cw1 * cosStep - sw1 * sinStep;
            sw = sw1 * cosStep + cw1 * sinStep;
        }

        re[k] = static_cast<T>(wEven * (static_cast<double>(samples[2 * k]) - mean) * voltsPerQ88);
        im[k] = static_cast<T>(wOdd * (static_cast<double>(samples[2 * k + 1]) - mean) * voltsPerQ88);
    }
    if(!transform<T>({re.data, half}, {im.data, half})) return {};

    const WindowInfo winInfo = window == SpectrumWindow::Kaiser
        ? WindowInfo{sumW / size, (size * sumW2) / (sumW * sumW), c.halfWidth}
        : describeWindow(window, n);
    const double invNorm = 1.0 / (winInfo.coherentGain * size);
    const double dcV = std::fabs(scale.fromQ88(mean));
    bins[0] = static_cast<float>(dcV);
    // Nyquist bin X[N/2] = Re(Z[0]) - Im(Z[0])
    bins[half] = static_cast<float>(std::fabs(static_cast<double>(re[0]) - static_cast<double>(im[0])) * invNorm);

    // Unpack X[k] and X[half - k] for k = 1 .. half/2 using W_N^k = cos(-2*pi*k/N) + j*sin(-2*pi*k/N)
    const double twDc = std::cos(-angleStep);
    const double twDs = std::sin(-angleStep);
    double wr = twDc;
    double wi = twDs;
    const double acScale = kSqrtTwo * invNorm;
    const std::size_t quarter = half / 2;
    for(std::size_t k = 1; k <= quarter; ++k) {
        const std::size_t m = half - k;
        const double zkr = static_cast<double>(re[k]);
        const double zki = static_cast<double>(im[k]);
        const double zmr = static_cast<double>(re[m]);
        const double zmi = static_cast<double>(im[m]);
        const double er = 0.5 * (zkr + zmr);
        const double ei = 0.5 * (zki - zmi);
        const double orr = 0.5 * (zki + zmi);
        const double ori = 0.5 * (zmr - zkr);
        const double tr = wr * orr - wi * ori;
        const double ti = wr * ori + wi * orr;
        const double xkr = er + tr;
        const double xki = ei + ti;
        bins[k] = static_cast<float>(std::hypot(xkr, xki) * acScale);
        if(m != k) {
            const double xmr = er - tr;
            const double xmi = ti - ei;
            bins[m] = static_cast<float>(std::hypot(xmr, xmi) * acScale);
        }
        const double nextWr = twDc * wr - twDs * wi;
        wi = twDs * wr + twDc * wi;
        wr = nextWr;
    }
    for(std::size_t i = 0; i <= half; ++i) {
        if(!std::isfinite(bins[i])) return {};
    }
    return {{bins.data, half + 1}, n, rate / size, winInfo, window};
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

// Exact finite periodic cosine-window response (or continuous Kaiser kernel) to a complex tone at binOffset.
double response(SpectrumWindow window, double n, double binOffset)
{
    if(window == SpectrumWindow::Kaiser) {
        const double piDelta = kPi * binOffset;
        const double diff = kKaiserBeta * kKaiserBeta - piDelta * piDelta;
        const double norm = kKaiserBeta / std::sinh(kKaiserBeta);
        if(diff > 1e-12) {
            const double s = std::sqrt(diff);
            return (std::sinh(s) / s) * norm;
        }
        if(diff < -1e-12) {
            const double s = std::sqrt(-diff);
            return std::fabs(std::sin(s) / s) * norm;
        }
        return norm;
    }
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
    if(window == SpectrumWindow::Kaiser) {
        const double invI0Beta = 1.0 / besselI0(kKaiserBeta);
        double sumW = 0.0;
        double sumW2 = 0.0;
        for(std::size_t i = 0; i < size; ++i) {
            const double w = kaiserSample(i, size, invI0Beta);
            sumW += w;
            sumW2 += w * w;
        }
        const double n = static_cast<double>(size);
        return {sumW / n, (n * sumW2) / (sumW * sumW), c.halfWidth};
    }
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
        if(s.kind == SpectrumWindow::Rectangular) {
            // Exact sinc neighbor-ratio estimator for Rectangular window: |sinc(1-d)| / |sinc(d)| = d / (1-d).
            if(right >= left && height + right > 0.0) {
                shift = clampValue(right / (height + right), 0.0, 0.5);
            } else if(height + left > 0.0) {
                shift = -clampValue(left / (height + left), 0.0, 0.5);
            }
        } else if(left > floor && right > floor) {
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
    // Check all AC bins first: if the dominant AC tone falls inside the DC window lobe
    // (bin < mainLobeHalfWidth), report invalid instead of misidentifying a harmonic/noise bin.
    const auto width = static_cast<std::size_t>(s.window.mainLobeHalfWidth);
    if(width >= s.bins.size) return metrics;
    const auto rawPeak = static_cast<std::size_t>(
        std::max_element(s.bins.begin() + 1, s.bins.end()) - s.bins.begin());
    if(rawPeak < width) return metrics;
    const auto peak = rawPeak;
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

SpectrumPeakTable findTopSpectrumPeaks(SpectrumView s, std::size_t maxPeaks, unsigned highestHarmonic)
{
    SpectrumPeakTable table{};
    if(!validSpectrum(s) || maxPeaks == 0) return table;
    const std::size_t limit = std::min<std::size_t>(maxPeaks, 8);
    const std::size_t guard = static_cast<std::size_t>(std::max(1, s.window.mainLobeHalfWidth));
    if(guard >= s.bins.size) return table;

    std::size_t chosenBins[8]{};
    std::size_t chosenCount = 0;

    // Greedy distinct peak selection separated by at least mainLobeHalfWidth bins.
    for(std::size_t slot = 0; slot < limit; ++slot) {
        std::size_t bestBin = 0;
        float bestVal = 0.0f;
        for(std::size_t i = guard; i < s.bins.size; ++i) {
            const float v = s.bins[i];
            if(!(v > bestVal) || !std::isfinite(v)) continue;
            // Must be a local maximum (strictly >= immediate neighbors).
            if(v < s.bins[i - 1] || (i + 1 < s.bins.size && v < s.bins[i + 1])) continue;
            bool tooClose = false;
            for(std::size_t c = 0; c < chosenCount; ++c) {
                const std::size_t prev = chosenBins[c];
                const std::size_t dist = i > prev ? (i - prev) : (prev - i);
                if(dist < guard) {
                    tooClose = true;
                    break;
                }
            }
            if(tooClose) continue;
            bestVal = v;
            bestBin = i;
        }
        if(bestBin == 0 || !(bestVal > 0.0f)) break;
        const SpectrumPeak p = peakAt(s, bestBin);
        if(!p.valid) break;
        chosenBins[chosenCount] = bestBin;
        SpectrumPeakEntry& entry = table.peaks[chosenCount++];
        entry.bin = p.bin;
        entry.binOffset = p.binOffset;
        entry.frequencyHz = p.frequencyHz;
        entry.vrms = p.vrms;
        entry.dbv = 20.0 * std::log10(std::max(p.vrms, 1e-15));
        entry.harmonicOrder = 0;
        entry.valid = true;
    }
    table.count = chosenCount;

    // Annotate fundamental (H1) and harmonics (H2..highestHarmonic, accounting for Nyquist folding).
    if(table.count > 0 && highestHarmonic >= 1) {
        table.peaks[0].harmonicOrder = 1;
        const double f1Bin = static_cast<double>(table.peaks[0].bin) + table.peaks[0].binOffset;
        const double n = static_cast<double>(s.fftSize);
        const double tol = std::max(0.75, 0.5 * static_cast<double>(guard));
        for(std::size_t i = 1; i < table.count; ++i) {
            const double pkBin = static_cast<double>(table.peaks[i].bin) + table.peaks[i].binOffset;
            for(unsigned h = 2; h <= highestHarmonic; ++h) {
                const double expected = std::fabs(std::remainder(f1Bin * static_cast<double>(h), n));
                if(std::fabs(pkBin - expected) <= tol) {
                    table.peaks[i].harmonicOrder = h;
                    break;
                }
            }
        }
    }
    return table;
}

bool SpectrumAverager::accumulate(Span<const float> currentVrms, Span<float> stateVrms,
                                  SpectrumAvgMode mode, std::uint32_t maxAverageCount)
{
    if(!currentVrms.data || !stateVrms.data || currentVrms.size == 0 || currentVrms.size != stateVrms.size) {
        return false;
    }
    const std::size_t n = currentVrms.size;
    const bool modeOrSizeChanged = (mode != lastMode_) || (n != lastSize_);
    if(mode == SpectrumAvgMode::Off || count_ == 0 || modeOrSizeChanged) {
        for(std::size_t i = 0; i < n; ++i) {
            const float v = currentVrms[i];
            stateVrms[i] = (std::isfinite(v) && v >= 0.0f) ? v : 0.0f;
        }
        lastMode_ = mode;
        lastSize_ = n;
        count_ = (mode == SpectrumAvgMode::Off) ? 0u : 1u;
        return true;
    }
    const std::uint32_t cap = maxAverageCount > 0 ? maxAverageCount : 1u;
    const std::uint32_t effCount = count_ < cap ? (count_ + 1u) : cap;
    const double alpha = 1.0 / static_cast<double>(effCount);
    const double beta = 1.0 - alpha;
    for(std::size_t i = 0; i < n; ++i) {
        const float raw = currentVrms[i];
        const float cur = (std::isfinite(raw) && raw >= 0.0f) ? raw : 0.0f;
        const float prev = (std::isfinite(stateVrms[i]) && stateVrms[i] >= 0.0f) ? stateVrms[i] : 0.0f;
        if(mode == SpectrumAvgMode::Rms) {
            const double pwr = beta * static_cast<double>(prev) * static_cast<double>(prev) +
                               alpha * static_cast<double>(cur) * static_cast<double>(cur);
            stateVrms[i] = static_cast<float>(std::sqrt(std::max(0.0, pwr)));
        } else if(mode == SpectrumAvgMode::MaxHold) {
            stateVrms[i] = std::max(prev, cur);
        } else if(mode == SpectrumAvgMode::MinHold) {
            stateVrms[i] = std::min(prev, cur);
        }
    }
    if(count_ < cap) {
        ++count_;
    }
    return true;
}

} // namespace freescope::dsp
