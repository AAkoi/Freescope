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
    const double phase = kTau * static_cast<double>(index) / static_cast<double>(kFftSize - 1);
    switch(window) {
        case SpectrumWindow::Hann: return 0.5 - 0.5 * std::cos(phase);
        case SpectrumWindow::Hamming: return 0.54 - 0.46 * std::cos(phase);
        case SpectrumWindow::Rectangular: return 1.0;
        case SpectrumWindow::Blackman:
            return 0.42 - 0.5 * std::cos(phase) + 0.08 * std::cos(2.0 * phase);
    }
    return 1.0;
}

void transform(std::array<std::complex<double>, kFftSize>& values)
{
    for(std::size_t i = 1, j = 0; i < kFftSize; ++i) {
        std::size_t bit = kFftSize >> 1;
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

    for(std::size_t length = 2; length <= kFftSize; length <<= 1) {
        const double angle = -kTau / static_cast<double>(length);
        const std::complex<double> root(std::cos(angle), std::sin(angle));
        const std::size_t halfLength = length / 2;
        for(std::size_t start = 0; start < kFftSize; start += length) {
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
    std::array<std::complex<double>, kFftSize> samples{};
    double weightSum = 0.0;
    const double stepSeconds = model.secondsPerDivision() * 10.0 / static_cast<double>(kFftSize);
    const double startSeconds = model.screenTime(0.0);
    const std::size_t sourceChannel =
        (model.mathEnabled() && model.mathOperation() == MathOperation::Fft)
            ? model.mathSourceA()
            : model.selectedChannelIndex();
    for(std::size_t i = 0; i < kFftSize; ++i) {
        const double weight = windowWeight(model.spectrumWindow(), i);
        weightSum += weight;
        const double time = startSeconds + static_cast<double>(i) * stepSeconds;
        samples[i] = {model.sampleVoltage(sourceChannel, time) * weight, 0.0};
    }
    transform(samples);

    const double sampleRate = 1.0 / stepSeconds;
    const double amplitudeScale = weightSum > 0.0 ? 2.0 / weightSum : 0.0;
    for(std::size_t bin = 0; bin < kFftMagnitudeBinCount; ++bin) {
        double amplitude = std::abs(samples[bin]) * amplitudeScale;
        if(bin == 0 || bin == kFftSize / 2) {
            amplitude *= 0.5;
        }
        /* DC (bin 0) and Nyquist (bin N/2) RMS equal their magnitude; AC sinusoids have RMS = amplitude / sqrt(2). */
        const double rms = (bin == 0 || bin == kFftSize / 2) ? amplitude : (amplitude / std::sqrt(2.0));
        bins[bin] = 20.0 * std::log10(std::max(rms, 1e-15));
    }
    axis.startHz = 0.0;
    axis.stepHz = sampleRate / static_cast<double>(kFftSize);
    axis.referenceLevelDbV = 0.0;
    axis.decibelsPerDivision = 10.0;
    return true;
}

} // namespace freescope
