#include "core_fft.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>

namespace freescope {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTau = 2.0 * kPi;

double windowWeight(SpectrumWindow window, std::size_t index)
{
    /* Periodic window convention (2*pi*i/N) aligned with dsp/src/spectrum.cpp and SciPy fftbins=True. */
    const double phase = kTau * static_cast<double>(index) / static_cast<double>(kFftSize);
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
    }
    return 1.0;
}

template<std::size_t N>
void transformHalf(std::array<std::complex<double>, N>& values)
{
    for(std::size_t i = 1, j = 0; i < N; ++i) {
        std::size_t bit = N >> 1;
        for(; (j & bit) != 0; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if(i < j) {
            const auto temporary = values[i];
            values[i] = values[j];
            values[j] = temporary;
        }
    }

    for(std::size_t length = 2; length <= N; length <<= 1) {
        const double angle = -kTau / static_cast<double>(length);
        const std::complex<double> root(std::cos(angle), std::sin(angle));
        const std::size_t halfLength = length / 2;
        for(std::size_t start = 0; start < N; start += length) {
            std::complex<double> rotation(1.0, 0.0);
            for(std::size_t offset = 0; offset < halfLength; ++offset) {
                const auto even = values[start + offset];
                const auto odd = values[start + offset + halfLength] * rotation;
                values[start + offset] = even + odd;
                values[start + offset + halfLength] = even - odd;
                rotation *= root;
            }
        }
    }
}

} // namespace

bool calculateFft(const ScopeModel& model, double* bins, std::size_t capacity, SpectrumAxis& axis)
{
    if(bins == nullptr || capacity < kFftMagnitudeBinCount) {
        return false;
    }
    constexpr std::size_t kHalf = kFftSize / 2;
    /* Packed real-input FFT halves both compute (~2x) and stack workspace (8 KiB vs 16 KiB). */
    std::array<std::complex<double>, kHalf> packed{};
    const double stepSeconds = model.secondsPerDivision() * 10.0 / static_cast<double>(kFftSize);
    const double startSeconds = model.screenTime(0.0);
    const std::size_t sourceChannel =
        (model.mathEnabled() && model.mathOperation() == MathOperation::Fft)
            ? model.mathSourceA()
            : model.selectedChannelIndex();

    /* First pass: compute exact capture DC mean so DC does not leak through the window into AC bins. */
    double dcSum = 0.0;
    for(std::size_t i = 0; i < kFftSize; ++i) {
        const double v = model.sampleVoltage(sourceChannel, startSeconds + static_cast<double>(i) * stepSeconds);
        if(!std::isfinite(v)) {
            return false;
        }
        dcSum += v;
    }
    const double dcMean = dcSum / static_cast<double>(kFftSize);

    double weightSum = 0.0;
    for(std::size_t k = 0; k < kHalf; ++k) {
        const std::size_t i0 = 2 * k;
        const std::size_t i1 = i0 + 1;
        const double w0 = windowWeight(model.spectrumWindow(), i0);
        const double w1 = windowWeight(model.spectrumWindow(), i1);
        weightSum += w0 + w1;
        const double v0 = (model.sampleVoltage(sourceChannel, startSeconds + static_cast<double>(i0) * stepSeconds) - dcMean) * w0;
        const double v1 = (model.sampleVoltage(sourceChannel, startSeconds + static_cast<double>(i1) * stepSeconds) - dcMean) * w1;
        packed[k] = {v0, v1};
    }
    transformHalf<kHalf>(packed);

    const double sampleRate = 1.0 / stepSeconds;
    const double invWeight = weightSum > 0.0 ? (1.0 / weightSum) : 0.0;
    const double acScale = std::sqrt(2.0) * invWeight;

    /* DC bin reported directly from unwindowed mean; Nyquist from Re(Z[0]) - Im(Z[0]). */
    bins[0] = 20.0 * std::log10(std::max(std::abs(dcMean), 1e-15));
    const double nyquistRms = std::abs(packed[0].real() - packed[0].imag()) * invWeight;
    bins[kHalf] = 20.0 * std::log10(std::max(nyquistRms, 1e-15));

    const double angleStep = -kTau / static_cast<double>(kFftSize);
    const double twDc = std::cos(angleStep);
    const double twDs = std::sin(angleStep);
    double wr = twDc;
    double wi = twDs;
    constexpr std::size_t kQuarter = kHalf / 2;
    for(std::size_t k = 1; k <= kQuarter; ++k) {
        const std::size_t m = kHalf - k;
        const auto zk = packed[k];
        const auto zm = packed[m];
        const double er = 0.5 * (zk.real() + zm.real());
        const double ei = 0.5 * (zk.imag() - zm.imag());
        const double orr = 0.5 * (zk.imag() + zm.imag());
        const double ori = 0.5 * (zm.real() - zk.real());
        const double tr = wr * orr - wi * ori;
        const double ti = wr * ori + wi * orr;
        const double rmsK = std::hypot(er + tr, ei + ti) * acScale;
        bins[k] = 20.0 * std::log10(std::max(rmsK, 1e-15));
        if(m != k) {
            const double rmsM = std::hypot(er - tr, ti - ei) * acScale;
            bins[m] = 20.0 * std::log10(std::max(rmsM, 1e-15));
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

} // namespace freescope
