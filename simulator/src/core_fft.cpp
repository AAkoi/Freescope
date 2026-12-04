#include "core_fft.hpp"
#include "scope_model_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>

namespace freescope {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTau = 2.0 * kPi;
constexpr double kSqrtTwo = 1.4142135623730950488;
constexpr double kKaiserBeta = 8.0;
constexpr std::size_t kMaxFftPoints = 16384;
constexpr std::size_t kMaxHalfPoints = kMaxFftPoints / 2;

struct WindowCoeffs {
    std::array<double, 5> a;
    int count;
    int halfWidth;
};

WindowCoeffs windowCoeffs(SpectrumWindow window)
{
    switch(window) {
        case SpectrumWindow::Rectangular: return {{{1.0}}, 1, 1};
        case SpectrumWindow::Hann: return {{{0.5, -0.5}}, 2, 2};
        case SpectrumWindow::Hamming: return {{{0.54, -0.46}}, 2, 2};
        case SpectrumWindow::Blackman: return {{{0.42, -0.50, 0.08}}, 3, 3};
        case SpectrumWindow::BlackmanHarris: return {{{0.35875, -0.48829, 0.14128, -0.01168}}, 4, 4};
        case SpectrumWindow::FlatTop: return {{{0.21557895, -0.41663158, 0.277263158, -0.083578947, 0.006947368}}, 5, 5};
        case SpectrumWindow::Kaiser: return {{{1.0}}, 0, 4};
    }
    return {{{0.5, -0.5}}, 2, 2};
}

double besselI0(double x)
{
    const double quarterX2 = 0.25 * x * x;
    double sum = 1.0;
    double term = 1.0;
    for(int k = 1; k <= 28; ++k) {
        term *= quarterX2 / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if(term <= sum * 1e-16) {
            break;
        }
    }
    return sum;
}

// Symmetric static LUT for periodic Kaiser(beta=8.0) window (computed once per N; zero heap/stack).
struct KaiserLutCache {
    std::size_t n = 0;
    double sumW = 0.0;
    double sumW2 = 0.0;
    double weights[kMaxHalfPoints + 1]{};
};

KaiserLutCache g_kaiserLut{};

const KaiserLutCache& getKaiserLut(std::size_t n)
{
    const std::size_t clamped = std::clamp<std::size_t>(n, 64u, kMaxFftPoints);
    if(g_kaiserLut.n == clamped) {
        return g_kaiserLut;
    }
    const std::size_t half = clamped / 2u;
    const double invI0Beta = 1.0 / besselI0(kKaiserBeta);
    double sumW = 0.0;
    double sumW2 = 0.0;
    for(std::size_t i = 0; i <= half; ++i) {
        const double u = (2.0 * static_cast<double>(i)) / static_cast<double>(clamped) - 1.0;
        const double arg = std::max(0.0, 1.0 - u * u);
        const double w = besselI0(kKaiserBeta * std::sqrt(arg)) * invI0Beta;
        g_kaiserLut.weights[i] = w;
        if(i == 0u || i == half) {
            sumW += w;
            sumW2 += w * w;
        } else {
            // Periodic Kaiser satisfies w[clamped - i] == w[i] for 1 <= i < half.
            sumW += 2.0 * w;
            sumW2 += 2.0 * w * w;
        }
    }
    g_kaiserLut.n = clamped;
    g_kaiserLut.sumW = sumW;
    g_kaiserLut.sumW2 = sumW2;
    return g_kaiserLut;
}

double windowWeightN(SpectrumWindow window, std::size_t index, std::size_t n, double invI0Beta)
{
    if(window == SpectrumWindow::Kaiser) {
        const auto& lut = getKaiserLut(n);
        const std::size_t half = lut.n / 2u;
        const std::size_t symIdx = index <= half ? index : (lut.n - index);
        (void)invI0Beta;
        return lut.weights[symIdx];
    }
    const double phase = kTau * static_cast<double>(index) / static_cast<double>(n);
    switch(window) {
        case SpectrumWindow::Hann: return 0.5 - 0.5 * std::cos(phase);
        case SpectrumWindow::Hamming: return 0.54 - 0.46 * std::cos(phase);
        case SpectrumWindow::Rectangular: return 1.0;
        case SpectrumWindow::Blackman:
            return 0.42 - 0.5 * std::cos(phase) + 0.08 * std::cos(2.0 * phase);
        case SpectrumWindow::BlackmanHarris:
            return 0.35875 - 0.48829 * std::cos(phase) + 0.14128 * std::cos(2.0 * phase) -
                   0.01168 * std::cos(3.0 * phase);
        case SpectrumWindow::FlatTop:
            return 0.21557895 - 0.41663158 * std::cos(phase) + 0.277263158 * std::cos(2.0 * phase) -
                   0.083578947 * std::cos(3.0 * phase) + 0.006947368 * std::cos(4.0 * phase);
        case SpectrumWindow::Kaiser:
            return 1.0;
    }
    return 1.0;
}

double windowResponse(SpectrumWindow window, double n, double binOffset)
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
    const auto c = windowCoeffs(window);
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

void transformComplexInPlace(double* re, double* im, std::size_t n)
{
    for(std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for(; (j & bit) != 0; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if(i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for(std::size_t length = 2; length <= n; length <<= 1) {
        const std::size_t half = length >> 1;
        const double phase = -kTau / static_cast<double>(length);
        const double dc = std::cos(phase);
        const double ds = std::sin(phase);
        double wr = 1.0;
        double wi = 0.0;
        for(std::size_t j = 0; j < half; ++j) {
            for(std::size_t i = j; i < n; i += length) {
                const std::size_t b = i + half;
                const double tr = wr * re[b] - wi * im[b];
                const double ti = wr * im[b] + wi * re[b];
                re[b] = re[i] - tr;
                im[b] = im[i] - ti;
                re[i] += tr;
                im[i] += ti;
            }
            const double nextWr = dc * wr - ds * wi;
            wi = ds * wr + dc * wi;
            wr = nextWr;
        }
    }
}

struct InterpolatedPeak {
    std::size_t bin = 0;
    double binOffset = 0.0;
    double frequencyHz = 0.0;
    double vrms = 0.0;
    bool valid = false;
};

InterpolatedPeak interpolatePeakAt(const float* vrmsBins, std::size_t binCount, std::size_t fftSize,
                                   double binHz, SpectrumWindow window, std::size_t peak)
{
    if(peak == 0 || peak >= binCount) return {};
    double height = static_cast<double>(vrmsBins[peak]);
    if(!(height > 0.0) || !std::isfinite(height)) return {};
    double shift = 0.0;
    const std::size_t offset = window == SpectrumWindow::FlatTop ? 2u : 1u;
    if(peak > offset && peak + offset < binCount) {
        const double left = static_cast<double>(vrmsBins[peak - offset]);
        const double right = static_cast<double>(vrmsBins[peak + offset]);
        const double floor = height * 1e-12;
        const double a = std::log(std::max(left, floor) / height);
        const double b = std::log(std::max(right, floor) / height);
        if(a + b < 0.0) {
            shift = std::clamp(0.5 * static_cast<double>(offset) * (a - b) / (a + b), -0.5, 0.5);
        }
        const double n = static_cast<double>(fftSize);
        if(window == SpectrumWindow::Rectangular) {
            if(right >= left && height + right > 0.0) {
                shift = std::clamp(right / (height + right), 0.0, 0.5);
            } else if(height + left > 0.0) {
                shift = -std::clamp(left / (height + left), 0.0, 0.5);
            }
        } else if(left > floor && right > floor) {
            double lo = -0.5;
            double hi = 0.5;
            const double ratio = right / left;
            for(int iter = 0; iter < 18; ++iter) {
                const double mid = 0.5 * (lo + hi);
                if(windowResponse(window, n, static_cast<double>(offset) - mid) <
                   ratio * windowResponse(window, n, static_cast<double>(offset) + mid)) {
                    lo = mid;
                } else {
                    hi = mid;
                }
            }
            shift = 0.5 * (lo + hi);
        }
        const double resp = windowResponse(window, n, shift);
        if(resp > 1e-9) {
            height /= resp;
        }
    }
    return {peak, shift, (static_cast<double>(peak) + shift) * binHz, height, true};
}

double logRatioDb(double num, double den)
{
    if(num <= 0.0 && den <= 0.0) return 0.0;
    if(den <= 1e-30) return 140.0;
    if(num <= 1e-30) return -140.0;
    return 10.0 * std::log10(num / den);
}

// Static zero-heap, zero-stack workspace for up to 16384-point packed real FFT + averaging.
struct SpectrumWorkspace {
    double re[kMaxHalfPoints]{};
    double im[kMaxHalfPoints]{};
    float rawVrms[kMaxHalfPoints + 1]{};
    float avgVrms[kMaxHalfPoints + 1]{};

    const ScopeModel* owner = nullptr;
    std::size_t sourceChannel = 0;
    std::size_t requestedN = 0;
    std::size_t fftSize = 0;
    double lastSampleRateHz = 0.0;
    SpectrumWindow window = SpectrumWindow::Hann;
    SpectrumAvgMode avgMode = SpectrumAvgMode::Off;
    std::uint32_t resetGen = 0;
    std::uint64_t configHash = 0;
    std::uint64_t lastWaveRev = 0;
    std::uint64_t lastModelRev = 0;
    std::uint32_t avgCount = 0;
    SpectrumAnalysisResult cachedResult{};
    bool hasCached = false;
};

SpectrumWorkspace g_spectrumWs{};

std::uint64_t spectrumConfigHash(const ScopeModel& model, std::size_t ch)
{
    std::uint64_t h = 1469598103934665603ULL;
    auto mix = [&](std::uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    const auto& c = model.channels()[ch];
    mix(static_cast<std::uint64_t>(std::llround(model.secondsPerDivision() * 1e12)));
    mix(static_cast<std::uint64_t>(std::llround(model.spectrumSpanHz())));
    mix(static_cast<std::uint64_t>(std::llround(c.voltsPerDivision * 1e6)));
    mix(static_cast<std::uint64_t>(c.probeRatioIndex));
    mix(static_cast<std::uint64_t>(c.coupling));
    mix(c.invert ? 1ULL : 0ULL);
    mix(static_cast<std::uint64_t>(model.memoryDepth()));
    mix(static_cast<std::uint64_t>(model.spectrumFftPointCount()));
    mix(static_cast<std::uint64_t>(std::llround(model.effectiveSampleRateHz())));
    if(const ExternalCaptureView* ext = model.externalCapture(); ext != nullptr && ch < ext->channelCount) {
        const double chFs = ext->channels[ch].sampleRateHz;
        if(std::isfinite(chFs) && chFs > 0.0) {
            mix(static_cast<std::uint64_t>(std::llround(chFs)));
        }
        mix(static_cast<std::uint64_t>(ext->channels[ch].sampleCount));
    }
    return h;
}

bool computePackedRealFft(const ScopeModel& model, std::size_t sourceChannel, std::size_t requestedN,
                          SpectrumWindow window, double* re, double* im, float* outVrms,
                          std::size_t& actualN, double& sampleRateHz, double& enbwBins,
                          double& coherentGain)
{
    std::size_t n = std::clamp<std::size_t>(requestedN, 64u, kMaxFftPoints);
    // Ensure power of two.
    std::size_t p2 = 64u;
    while((p2 << 1) <= n) p2 <<= 1;
    n = p2;

    const ExternalCaptureView* ext = model.externalCapture();
    bool useDirectCapture = false;
    std::size_t extStart = 0;
    std::size_t extDecim = 1;
    std::size_t extCount = 0;
    double extVoltsPerQ88 = 0.0;
    double extOffsetVolts = 0.0;
    double extProbe = 1.0;
    bool extAc = false;
    bool extGnd = false;
    const std::int16_t* extSamples = nullptr;

    if(ext != nullptr && sourceChannel < ext->channelCount) {
        const auto& cap = ext->channels[sourceChannel];
        if(cap.samples != nullptr && cap.sampleCount >= 64u && cap.sampleRateHz > 0.0 &&
           std::isfinite(cap.sampleRateHz) && cap.voltsPerCode > 0.0 && std::isfinite(cap.voltsPerCode)) {
            // Clamp FFT size to largest power-of-two available in the captured record so we never
            // distort spectrum with zero-padding or lossy interpolation.
            while(n > cap.sampleCount && n > 64u) {
                n >>= 1;
            }
            if(n <= cap.sampleCount) {
                useDirectCapture = true;
                extSamples = cap.samples;
                extCount = cap.sampleCount;
                extDecim = scope_model_internal::externalSpectrumDecimation(
                    cap.sampleCount, n, cap.sampleRateHz, model.spectrumSpanHz());
                sampleRateHz = cap.sampleRateHz / static_cast<double>(extDecim);
                // Center FFT window around trigger time (or record midpoint) inside the captured buffer.
                const double trigIdxD = ext->triggerTimeSeconds * cap.sampleRateHz - static_cast<double>(cap.firstSample);
                std::size_t centerIdx = cap.sampleCount / 2u;
                if(std::isfinite(trigIdxD) && trigIdxD >= 0.0 && trigIdxD < static_cast<double>(cap.sampleCount)) {
                    centerIdx = static_cast<std::size_t>(trigIdxD);
                }
                const std::size_t rawSpan = n * extDecim;
                const std::size_t halfWin = rawSpan / 2u;
                if(centerIdx <= halfWin) extStart = 0u;
                else if(centerIdx + halfWin >= cap.sampleCount) extStart = cap.sampleCount - rawSpan;
                else extStart = centerIdx - halfWin;

                constexpr double kProbeMult[4] = {1.0, 10.0, 100.0, 1000.0};
                const auto& chCfg = model.channels()[sourceChannel];
                extProbe = kProbeMult[std::clamp(chCfg.probeRatioIndex, 0, 3)];
                extVoltsPerQ88 = (cap.voltsPerCode / 256.0) * extProbe;
                extOffsetVolts = cap.offsetVolts * extProbe;
                extAc = chCfg.coupling == Coupling::AC;
                extGnd = chCfg.coupling == Coupling::GND;
            }
        }
    }

    actualN = n;
    const std::size_t half = n / 2u;
    const double nD = static_cast<double>(n);

    double stepSeconds = 0.0;
    double startSeconds = 0.0;
    if(!useDirectCapture) {
        sampleRateHz = scope_model_internal::offlineSpectrumSampleRateHz(
            model.effectiveSampleRateHz(), model.spectrumSpanHz());
        stepSeconds = 1.0 / sampleRateHz;
        if(!(stepSeconds > 0.0) || !std::isfinite(stepSeconds)) return false;
        startSeconds = model.screenTime(0.5) - 0.5 * nD * stepSeconds;
    }

    // Brick-wall band-limited offline evaluator when sampleRateHz < 8 MSa/s:
    // models an ideal anti-aliasing / DDC decimation filter (< 0.45 * fs) so out-of-band
    // simulated tones (e.g. 750 kHz / 1.37 MHz / 2.91 MHz at 200 kSa/s) never fold back as false peaks.
    const bool useOfflineBandLimit = (!useDirectCapture && sampleRateHz < 8.0e6 &&
                                      !(model.busConfig().enabled && model.busConfig().demo) &&
                                      sourceChannel < kChannelCount);
    const auto& offlineCh = model.channels()[std::min(sourceChannel, kChannelCount - 1u)];
    const double offlineProbe = scope_model_internal::probeRatioScale(offlineCh.probeRatioIndex);
    const double offlineCutoffHz = 0.45 * sampleRateHz;
    const double offlineNoiseScale = (model.acquisitionMode() == AcquisitionMode::HighRes)
                                         ? 0.25
                                         : (model.acquisitionMode() == AcquisitionMode::Average
                                                ? (1.0 / std::sqrt(static_cast<double>(std::max<std::size_t>(1u, model.averageCount()))))
                                                : 1.0);
    const auto sampleOffline = [&](double t) -> double {
        if(!useOfflineBandLimit) {
            return model.sampleVoltage(sourceChannel, t);
        }
        if(offlineCh.coupling == Coupling::GND) {
            return 0.0;
        }
        const double f0 = offlineCh.frequencyHz;
        const double amp = offlineCh.peakToPeakVolts * 0.5;
        const double phi0 = offlineCh.phaseRadians;
        const double tauT = kTau * (t - offlineCh.skewSeconds);
        double sig = 0.0;
        if(f0 > 0.0 && f0 < offlineCutoffHz) {
            switch(offlineCh.waveform) {
                case Waveform::Sine:
                    sig = amp * std::sin(tauT * f0 + phi0);
                    break;
                case Waveform::Square: {
                    const int maxK = std::min(31, static_cast<int>(offlineCutoffHz / f0));
                    for(int k = 1; k <= maxK; k += 2) {
                        sig += (4.0 / (kPi * static_cast<double>(k))) * amp *
                               std::sin(static_cast<double>(k) * (tauT * f0 + phi0));
                    }
                    break;
                }
                case Waveform::Triangle: {
                    const int maxK = std::min(31, static_cast<int>(offlineCutoffHz / f0));
                    for(int k = 1, sign = 1; k <= maxK; k += 2, sign = -sign) {
                        sig += (8.0 / (kPi * kPi * static_cast<double>(k * k))) * static_cast<double>(sign) * amp *
                               std::sin(static_cast<double>(k) * (tauT * f0 + phi0));
                    }
                    break;
                }
                case Waveform::Pulse: {
                    const double d = scope_model_internal::kSimulationPulseDuty;
                    const double span = 1.0 - scope_model_internal::kSimulationPulseLow;
                    const int maxK = std::min(31, static_cast<int>(offlineCutoffHz / f0));
                    for(int k = 1; k <= maxK; ++k) {
                        const double kd = static_cast<double>(k);
                        const double ck = (2.0 * span / (kPi * kd)) * std::sin(kPi * kd * d);
                        sig += ck * amp * std::cos(kd * (tauT * f0 + phi0 - kPi * d));
                    }
                    break;
                }
            }
        }
        double noise = 0.0;
        if(1.37e6 < offlineCutoffHz) {
            noise += std::sin(kTau * 1.37e6 * t + static_cast<double>(sourceChannel));
        }
        if(2.91e6 < offlineCutoffHz) {
            noise += 0.5 * std::sin(kTau * 2.91e6 * t + static_cast<double>(sourceChannel) * 0.37);
        }
        noise *= offlineCh.peakToPeakVolts * 0.005 * offlineNoiseScale;
        return (sig + noise) * offlineProbe;
    };

    // Pass 1: exact DC mean over the N samples (removed before windowing to eliminate DC sidelobe leakage).
    double dcMean = 0.0;
    double extCodeMean = 0.0;
    if(useDirectCapture) {
        if(!extGnd) {
            if(extDecim <= 1u) {
                std::int64_t codeSum = 0;
                for(std::size_t i = 0; i < n; ++i) {
                    codeSum += extSamples[extStart + i];
                }
                extCodeMean = static_cast<double>(codeSum) / nD;
            } else {
                // Single-pass CIC-2 (Bartlett/triangular 2-stage) anti-alias decimation by extDecim.
                // Stores decimated Q8.8 codes in re[k] (even) and im[k] (odd) for Pass 2 without extra buffers.
                const auto safeSample = [&](std::size_t idx) -> std::int64_t {
                    return static_cast<std::int64_t>(extSamples[idx < extCount ? idx : (extCount - 1u)]);
                };
                std::int64_t box = 0;
                for(std::size_t j = 0; j < extDecim; ++j) {
                    box += safeSample(extStart + j);
                }
                const double invD2 = 1.0 / (static_cast<double>(extDecim) * static_cast<double>(extDecim));
                std::size_t p = extStart;
                double codeSumD = 0.0;
                for(std::size_t k = 0; k < half; ++k) {
                    std::int64_t tri0 = 0;
                    for(std::size_t r = 0; r < extDecim; ++r) {
                        tri0 += box;
                        box += safeSample(p + extDecim) - safeSample(p);
                        ++p;
                    }
                    std::int64_t tri1 = 0;
                    for(std::size_t r = 0; r < extDecim; ++r) {
                        tri1 += box;
                        box += safeSample(p + extDecim) - safeSample(p);
                        ++p;
                    }
                    const double y0 = static_cast<double>(tri0) * invD2;
                    const double y1 = static_cast<double>(tri1) * invD2;
                    re[k] = y0;
                    im[k] = y1;
                    codeSumD += y0 + y1;
                }
                extCodeMean = codeSumD / nD;
            }
            dcMean = extAc ? 0.0 : (extCodeMean * extVoltsPerQ88 + extOffsetVolts);
        }
    } else {
        double dcSum = 0.0;
        for(std::size_t i = 0; i < n; ++i) {
            const double v = sampleOffline(startSeconds + static_cast<double>(i) * stepSeconds);
            if(!std::isfinite(v)) return false;
            dcSum += v;
        }
        dcMean = dcSum / nD;
    }

    // Pass 2: window & pack real even/odd samples into N/2 complex array.
    const double invI0Beta = window == SpectrumWindow::Kaiser ? (1.0 / besselI0(kKaiserBeta)) : 0.0;
    const auto coeffs = windowCoeffs(window);
    const double angleStep = kTau / nD;
    const double cosStep = std::cos(angleStep);
    const double sinStep = std::sin(angleStep);
    double cw = 1.0;
    double sw = 0.0;
    double sumW = 0.0;
    double sumW2 = 0.0;

    for(std::size_t k = 0; k < half; ++k) {
        const std::size_t i0 = 2u * k;
        const std::size_t i1 = i0 + 1u;
        double w0 = 1.0;
        double w1 = 1.0;
        if(window == SpectrumWindow::Kaiser) {
            w0 = windowWeightN(window, i0, n, invI0Beta);
            w1 = windowWeightN(window, i1, n, invI0Beta);
        } else if(coeffs.count > 1) {
            auto evalCos = [&](double cosVal) {
                double prev = 1.0;
                double curr = cosVal;
                double w = coeffs.a[0];
                for(int t = 1; t < coeffs.count; ++t) {
                    w += coeffs.a[static_cast<std::size_t>(t)] * curr;
                    const double nxt = 2.0 * cosVal * curr - prev;
                    prev = curr;
                    curr = nxt;
                }
                return w;
            };
            w0 = evalCos(cw);
            const double cw1 = cw * cosStep - sw * sinStep;
            const double sw1 = sw * cosStep + cw * sinStep;
            w1 = evalCos(cw1);
            cw = cw1 * cosStep - sw1 * sinStep;
            sw = sw1 * cosStep + cw1 * sinStep;
        }
        sumW += w0 + w1;
        sumW2 += w0 * w0 + w1 * w1;

        double s0 = 0.0;
        double s1 = 0.0;
        if(useDirectCapture) {
            if(!extGnd) {
                if(extDecim <= 1u) {
                    s0 = (static_cast<double>(extSamples[extStart + i0]) - extCodeMean) * extVoltsPerQ88;
                    s1 = (static_cast<double>(extSamples[extStart + i1]) - extCodeMean) * extVoltsPerQ88;
                } else {
                    s0 = (re[k] - extCodeMean) * extVoltsPerQ88;
                    s1 = (im[k] - extCodeMean) * extVoltsPerQ88;
                }
            }
        } else {
            s0 = sampleOffline(startSeconds + static_cast<double>(i0) * stepSeconds) - dcMean;
            s1 = sampleOffline(startSeconds + static_cast<double>(i1) * stepSeconds) - dcMean;
        }
        re[k] = s0 * w0;
        im[k] = s1 * w1;
    }

    transformComplexInPlace(re, im, half);

    coherentGain = sumW / nD;
    enbwBins = (sumW > 0.0) ? ((nD * sumW2) / (sumW * sumW)) : 1.0;
    const double invWeight = sumW > 0.0 ? (1.0 / sumW) : 0.0;
    const double acScale = kSqrtTwo * invWeight;

    outVrms[0] = static_cast<float>(std::fabs(dcMean));
    outVrms[half] = static_cast<float>(std::fabs(re[0] - im[0]) * invWeight);

    const double twDc = std::cos(-angleStep);
    const double twDs = std::sin(-angleStep);
    double wr = twDc;
    double wi = twDs;
    const std::size_t quarter = half / 2u;
    for(std::size_t k = 1; k <= quarter; ++k) {
        const std::size_t m = half - k;
        const double zkr = re[k];
        const double zki = im[k];
        const double zmr = re[m];
        const double zmi = im[m];
        const double er = 0.5 * (zkr + zmr);
        const double ei = 0.5 * (zki - zmi);
        const double orr = 0.5 * (zki + zmi);
        const double ori = 0.5 * (zmr - zkr);
        const double tr = wr * orr - wi * ori;
        const double ti = wr * ori + wi * orr;
        outVrms[k] = static_cast<float>(std::hypot(er + tr, ei + ti) * acScale);
        if(m != k) {
            outVrms[m] = static_cast<float>(std::hypot(er - tr, ti - ei) * acScale);
        }
        const double nextWr = twDc * wr - twDs * wi;
        wi = twDs * wr + twDc * wi;
        wr = nextWr;
    }
    if(useDirectCapture && extDecim > 1u) {
        // Exact inverse CIC-2 droop compensation across the displayed passband (u <= 0.30,
        // covering span <= 0.25 * fs_eff with < 0.001 dB flatness without amplifying Nyquist noise).
        const double dD = static_cast<double>(extDecim);
        const std::size_t compMax = std::min(half - 1u, static_cast<std::size_t>(std::ceil(0.30 * nD)));
        for(std::size_t k = 1; k <= compMax; ++k) {
            const double u = static_cast<double>(k) / nD;
            const double num = std::sin(kPi * u);
            const double den = dD * std::sin(kPi * u / dD);
            if(den > 1e-12 && num > 1e-12) {
                const double r = num / den;
                const double invGain = std::min(1.0 / (r * r), 1.6);
                outVrms[k] = static_cast<float>(static_cast<double>(outVrms[k]) * invGain);
            }
        }
    }
    return true;
}

} // namespace

double spectrumWindowEnbwBins(SpectrumWindow window, std::size_t fftSize)
{
    const auto c = windowCoeffs(window);
    if(window == SpectrumWindow::Kaiser) {
        const auto& lut = getKaiserLut(fftSize);
        return (static_cast<double>(lut.n) * lut.sumW2) / (lut.sumW * lut.sumW);
    }
    double power = c.a[0] * c.a[0];
    for(int i = 1; i < c.count; ++i) {
        const double a = c.a[static_cast<std::size_t>(i)];
        power += 0.5 * a * a;
    }
    return power / (c.a[0] * c.a[0]);
}

bool calculateFft(const ScopeModel& model, double* bins, std::size_t capacity, SpectrumAxis& axis)
{
    if(bins == nullptr || capacity < kFftMagnitudeBinCount) {
        return false;
    }
    constexpr std::size_t kHalf = kFftSize / 2;
    std::array<double, kHalf> re{};
    std::array<double, kHalf> im{};
    const double stepSeconds = model.secondsPerDivision() * 10.0 / static_cast<double>(kFftSize);
    const double startSeconds = model.screenTime(0.0);
    const std::size_t sourceChannel =
        (model.mathEnabled() && model.mathOperation() == MathOperation::Fft)
            ? model.mathSourceA()
            : model.selectedChannelIndex();

    double dcSum = 0.0;
    for(std::size_t i = 0; i < kFftSize; ++i) {
        const double v = model.sampleVoltage(sourceChannel, startSeconds + static_cast<double>(i) * stepSeconds);
        if(!std::isfinite(v)) {
            return false;
        }
        dcSum += v;
    }
    const double dcMean = dcSum / static_cast<double>(kFftSize);

    const double invI0Beta = model.spectrumWindow() == SpectrumWindow::Kaiser ? (1.0 / besselI0(kKaiserBeta)) : 0.0;
    double weightSum = 0.0;
    for(std::size_t k = 0; k < kHalf; ++k) {
        const std::size_t i0 = 2 * k;
        const std::size_t i1 = i0 + 1;
        const double w0 = windowWeightN(model.spectrumWindow(), i0, kFftSize, invI0Beta);
        const double w1 = windowWeightN(model.spectrumWindow(), i1, kFftSize, invI0Beta);
        weightSum += w0 + w1;
        re[k] = (model.sampleVoltage(sourceChannel, startSeconds + static_cast<double>(i0) * stepSeconds) - dcMean) * w0;
        im[k] = (model.sampleVoltage(sourceChannel, startSeconds + static_cast<double>(i1) * stepSeconds) - dcMean) * w1;
    }
    transformComplexInPlace(re.data(), im.data(), kHalf);

    const double sampleRate = 1.0 / stepSeconds;
    const double invWeight = weightSum > 0.0 ? (1.0 / weightSum) : 0.0;
    const double acScale = kSqrtTwo * invWeight;

    bins[0] = 20.0 * std::log10(std::max(std::abs(dcMean), 1e-15));
    const double nyquistRms = std::abs(re[0] - im[0]) * invWeight;
    bins[kHalf] = 20.0 * std::log10(std::max(nyquistRms, 1e-15));

    const double angleStep = -kTau / static_cast<double>(kFftSize);
    const double twDc = std::cos(angleStep);
    const double twDs = std::sin(angleStep);
    double wr = twDc;
    double wi = twDs;
    constexpr std::size_t kQuarter = kHalf / 2;
    for(std::size_t k = 1; k <= kQuarter; ++k) {
        const std::size_t m = kHalf - k;
        const double er = 0.5 * (re[k] + re[m]);
        const double ei = 0.5 * (im[k] - im[m]);
        const double orr = 0.5 * (im[k] + im[m]);
        const double ori = 0.5 * (re[m] - re[k]);
        const double tr = wr * orr - wi * ori;
        const double ti = wr * ori + wi * orr;
        bins[k] = 20.0 * std::log10(std::max(std::hypot(er + tr, ei + ti) * acScale, 1e-15));
        if(m != k) {
            bins[m] = 20.0 * std::log10(std::max(std::hypot(er - tr, ti - ei) * acScale, 1e-15));
        }
        const double nextWr = twDc * wr - twDs * wi;
        wi = twDs * wr + twDc * wi;
        wr = nextWr;
    }
    axis.startHz = 0.0;
    axis.stepHz = sampleRate / static_cast<double>(kFftSize);
    axis.referenceLevelDbV = 0.0;
    axis.decibelsPerDivision = 10.0;
    return true;
}

bool calculateSpectrumAnalysis(const ScopeModel& model, SpectrumAnalysisResult& out)
{
    const std::size_t sourceChannel =
        (model.mathEnabled() && model.mathOperation() == MathOperation::Fft && !model.spectrumEnabled())
            ? model.mathSourceA()
            : model.selectedChannelIndex();
    const std::size_t reqN = model.spectrumFftPointCount();
    const SpectrumWindow win = model.spectrumWindow();
    const SpectrumAvgMode avgMode = model.spectrumAvgMode();
    const std::uint32_t resetGen = model.spectrumAvgResetGen();
    const std::uint64_t cfgHash = spectrumConfigHash(model, sourceChannel);
    const std::uint64_t waveRev = model.waveformRevision();
    const std::uint64_t modelRev = model.revision();

    const bool configChanged = !g_spectrumWs.hasCached ||
                               g_spectrumWs.owner != &model ||
                               g_spectrumWs.sourceChannel != sourceChannel ||
                               g_spectrumWs.requestedN != reqN ||
                               g_spectrumWs.window != win ||
                               g_spectrumWs.avgMode != avgMode ||
                               g_spectrumWs.resetGen != resetGen ||
                               g_spectrumWs.configHash != cfgHash;

    if(!configChanged && g_spectrumWs.lastWaveRev == waveRev && g_spectrumWs.lastModelRev == modelRev) {
        out = g_spectrumWs.cachedResult;
        return out.valid;
    }

    std::size_t actualN = reqN;
    double sampleRateHz = 0.0;
    double enbwBins = 1.5;
    double coherentGain = 0.5;
    if(!computePackedRealFft(model, sourceChannel, reqN, win,
                             g_spectrumWs.re, g_spectrumWs.im, g_spectrumWs.rawVrms,
                             actualN, sampleRateHz, enbwBins, coherentGain)) {
        out = {};
        return false;
    }

    const std::size_t binCount = actualN / 2u + 1u;
    const bool rateChanged = !(g_spectrumWs.lastSampleRateHz > 0.0) ||
                             std::fabs(g_spectrumWs.lastSampleRateHz - sampleRateHz) > sampleRateHz * 1e-9;
    const bool resetAvg = configChanged || rateChanged || g_spectrumWs.fftSize != actualN || avgMode == SpectrumAvgMode::Off;
    const bool waveAdvanced = g_spectrumWs.lastWaveRev != waveRev;

    if(resetAvg || g_spectrumWs.avgCount == 0u) {
        for(std::size_t i = 0; i < binCount; ++i) {
            g_spectrumWs.avgVrms[i] = g_spectrumWs.rawVrms[i];
        }
        g_spectrumWs.avgCount = (avgMode == SpectrumAvgMode::Off) ? 0u : 1u;
    } else if(waveAdvanced) {
        const std::uint32_t maxAvg = static_cast<std::uint32_t>(std::max<std::size_t>(model.averageCount(), 16u));
        const std::uint32_t effCount = g_spectrumWs.avgCount < maxAvg ? (g_spectrumWs.avgCount + 1u) : maxAvg;
        const double alpha = 1.0 / static_cast<double>(effCount);
        const double beta = 1.0 - alpha;
        for(std::size_t i = 0; i < binCount; ++i) {
            const float cur = g_spectrumWs.rawVrms[i];
            const float prev = g_spectrumWs.avgVrms[i];
            if(avgMode == SpectrumAvgMode::Rms) {
                const double pwr = beta * static_cast<double>(prev) * static_cast<double>(prev) +
                                   alpha * static_cast<double>(cur) * static_cast<double>(cur);
                g_spectrumWs.avgVrms[i] = static_cast<float>(std::sqrt(std::max(0.0, pwr)));
            } else if(avgMode == SpectrumAvgMode::MaxHold) {
                g_spectrumWs.avgVrms[i] = std::max(prev, cur);
            } else if(avgMode == SpectrumAvgMode::MinHold) {
                g_spectrumWs.avgVrms[i] = std::min(prev, cur);
            }
        }
        if(g_spectrumWs.avgCount < maxAvg) {
            ++g_spectrumWs.avgCount;
        }
    }

    const float* activeVrms = (avgMode == SpectrumAvgMode::Off) ? g_spectrumWs.rawVrms : g_spectrumWs.avgVrms;

    SpectrumAnalysisResult res{};
    res.fftSize = actualN;
    res.sourceChannel = sourceChannel;
    res.sampleRateHz = sampleRateHz;
    res.binHz = sampleRateHz / static_cast<double>(actualN);
    res.enbwBins = enbwBins;
    res.coherentGain = coherentGain;
    res.rbwHz = enbwBins * res.binHz;
    res.averageCount = g_spectrumWs.avgCount;

    const std::size_t maxBin = binCount - 1u;
    const std::size_t minVisible = std::min<std::size_t>(4u, maxBin);
    std::size_t spanBins = std::min<std::size_t>(256u, maxBin);
    if(res.binHz > 0.0) {
        const double ratio = model.spectrumSpanHz() / res.binHz;
        if(!std::isfinite(ratio) || ratio >= static_cast<double>(maxBin)) {
            spanBins = maxBin;
        } else if(ratio <= static_cast<double>(minVisible)) {
            spanBins = minVisible;
        } else {
            spanBins = static_cast<std::size_t>(std::ceil(ratio));
        }
    }
    const std::size_t visibleBins = std::clamp<std::size_t>(spanBins, minVisible, maxBin);
    res.maxShownHz = static_cast<double>(visibleBins) * res.binHz;

    // Max-hold projection into kSpectrumDisplayBins display points across [1..visibleBins]
    // so narrow peaks in 4096/16384-point FFTs never vanish when displayed.
    const std::size_t dispCount = std::min<std::size_t>(kSpectrumDisplayBins, visibleBins);
    res.displayCount = dispCount;
    for(std::size_t d = 0; d < dispCount; ++d) {
        const std::size_t b0 = 1u + (d * visibleBins) / dispCount;
        const std::size_t b1 = std::min<std::size_t>(visibleBins, std::max<std::size_t>(b0, ((d + 1u) * visibleBins) / dispCount));
        float peakV = 0.0f;
        for(std::size_t b = b0; b <= b1; ++b) {
            if(activeVrms[b] > peakV) peakV = activeVrms[b];
        }
        res.displayDbv[d] = static_cast<float>(20.0 * std::log10(std::max(static_cast<double>(peakV), 1e-7)));
    }

    // Spectral metrics (IEEE / ENBW-normalized bin power, identical to dsp::spectralMetrics).
    const auto coeffs = windowCoeffs(win);
    const std::size_t guard = static_cast<std::size_t>(std::max(1, coeffs.halfWidth));
    const auto binPwr = [&](std::size_t b) {
        const double v = static_cast<double>(activeVrms[b]);
        return (v * v) / enbwBins;
    };

    if(guard < binCount) {
        std::size_t rawPeak = 1u;
        for(std::size_t i = 2u; i < binCount; ++i) {
            if(activeVrms[i] > activeVrms[rawPeak]) rawPeak = i;
        }
        if(rawPeak >= guard && activeVrms[rawPeak] > 0.0f) {
            const InterpolatedPeak fund = interpolatePeakAt(activeVrms, binCount, actualN, res.binHz, win, rawPeak);
            if(fund.valid) {
                const double fundBin = static_cast<double>(fund.bin) + fund.binOffset;
                const double nD = static_cast<double>(actualN);
                const double guardD = static_cast<double>(guard);
                std::array<double, 8> harmBins{};
                for(std::size_t h = 0; h < harmBins.size(); ++h) {
                    harmBins[h] = std::fabs(std::remainder(fundBin * static_cast<double>(h + 2u), nD));
                }
                double sigPwr = 0.0;
                double distPwr = 0.0;
                double noisePwr = 0.0;
                double largestSpur = 0.0;
                for(std::size_t i = guard; i < binCount; ++i) {
                    const double idx = static_cast<double>(i);
                    const double p = binPwr(i);
                    if(std::fabs(idx - fundBin) < guardD) {
                        sigPwr += p;
                        continue;
                    }
                    bool isHarm = false;
                    for(std::size_t h = 0; h < 4u && !isHarm; ++h) { // H2..H5 for standard THD
                        isHarm = std::fabs(idx - harmBins[h]) < guardD;
                    }
                    if(isHarm) distPwr += p;
                    else noisePwr += p;

                    if(activeVrms[i] > 0.0f && activeVrms[i] >= activeVrms[i - 1u] &&
                       (i + 1u == binCount || activeVrms[i] >= activeVrms[i + 1u])) {
                        double spurPwr = 0.0;
                        const std::size_t lo = std::max(guard, i >= guard - 1u ? i - (guard - 1u) : 0u);
                        const std::size_t hi = std::min(maxBin, i + guard - 1u);
                        for(std::size_t j = lo; j <= hi; ++j) {
                            if(std::fabs(static_cast<double>(j) - fundBin) >= guardD) {
                                spurPwr += binPwr(j);
                            }
                        }
                        if(spurPwr > largestSpur) largestSpur = spurPwr;
                    }
                }
                if(sigPwr > 0.0) {
                    res.fundHz = fund.frequencyHz;
                    res.fundDbv = 20.0 * std::log10(std::max(fund.vrms, 1e-15));
                    res.snrDb = logRatioDb(sigPwr, noisePwr);
                    res.sinadDb = logRatioDb(sigPwr, noisePwr + distPwr);
                    res.thdDb = logRatioDb(distPwr, sigPwr);
                    res.thdPct = 100.0 * std::sqrt(std::max(0.0, distPwr / sigPwr));
                    res.sfdrDb = logRatioDb(sigPwr, largestSpur);
                    res.enob = std::clamp((res.sinadDb - 1.76091259) / 6.02059991, 0.0, 16.0);
                    res.metricsValid = true;
                }
            }
        }

        // Top-5 peaks within visible span (with H1..H9 harmonic tags).
        std::size_t chosen[kSpectrumMaxPeaks]{};
        std::size_t count = 0;
        for(std::size_t slot = 0; slot < kSpectrumMaxPeaks; ++slot) {
            std::size_t bestBin = 0;
            float bestVal = 0.0f;
            for(std::size_t i = guard; i <= visibleBins; ++i) {
                const float v = activeVrms[i];
                if(!(v > bestVal) || !std::isfinite(v)) continue;
                if(v < activeVrms[i - 1u] || (i + 1u < binCount && v < activeVrms[i + 1u])) continue;
                bool close = false;
                for(std::size_t c = 0; c < count; ++c) {
                    const std::size_t dist = i > chosen[c] ? (i - chosen[c]) : (chosen[c] - i);
                    if(dist < guard) {
                        close = true;
                        break;
                    }
                }
                if(close) continue;
                bestVal = v;
                bestBin = i;
            }
            if(bestBin == 0 || !(bestVal > 0.0f)) break;
            const InterpolatedPeak pk = interpolatePeakAt(activeVrms, binCount, actualN, res.binHz, win, bestBin);
            if(!pk.valid) break;
            chosen[count] = bestBin;
            SpectrumPeakSummary& dst = res.peaks[count++];
            dst.frequencyHz = pk.frequencyHz;
            dst.vrms = pk.vrms;
            dst.dbv = 20.0 * std::log10(std::max(pk.vrms, 1e-15));
            dst.displayFrac = res.maxShownHz > 0.0 ? std::clamp(pk.frequencyHz / res.maxShownHz, 0.0, 1.0) : 0.0;
            dst.harmonicOrder = 0;
            dst.valid = true;
        }
        res.peakCount = count;
        if(count > 0 && res.binHz > 0.0) {
            const double f1Bin = res.metricsValid ? (res.fundHz / res.binHz) : (res.peaks[0].frequencyHz / res.binHz);
            const double nD = static_cast<double>(actualN);
            const double tol = std::max(0.75, 0.5 * static_cast<double>(guard));
            for(std::size_t i = 0; i < count; ++i) {
                const double pkBin = res.peaks[i].frequencyHz / res.binHz;
                if(std::fabs(pkBin - f1Bin) <= tol) {
                    res.peaks[i].harmonicOrder = 1;
                    continue;
                }
                for(unsigned h = 2; h <= 9; ++h) {
                    const double expBin = std::fabs(std::remainder(f1Bin * static_cast<double>(h), nD));
                    if(std::fabs(pkBin - expBin) <= tol) {
                        res.peaks[i].harmonicOrder = static_cast<std::uint8_t>(h);
                        break;
                    }
                }
            }
        }
    }

    res.valid = true;
    g_spectrumWs.owner = &model;
    g_spectrumWs.sourceChannel = sourceChannel;
    g_spectrumWs.requestedN = reqN;
    g_spectrumWs.fftSize = actualN;
    g_spectrumWs.lastSampleRateHz = sampleRateHz;
    g_spectrumWs.window = win;
    g_spectrumWs.avgMode = avgMode;
    g_spectrumWs.resetGen = resetGen;
    g_spectrumWs.configHash = cfgHash;
    g_spectrumWs.lastWaveRev = waveRev;
    g_spectrumWs.lastModelRev = modelRev;
    g_spectrumWs.cachedResult = res;
    g_spectrumWs.hasCached = true;
    out = res;
    return true;
}

} // namespace freescope
