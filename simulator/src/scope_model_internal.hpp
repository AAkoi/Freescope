#pragma once

#include "scope_model.hpp"

#include <algorithm>

namespace freescope::scope_model_internal {

inline double probeRatioScale(int index)
{
    constexpr std::array<double, 4> scales{1.0, 10.0, 100.0, 1000.0};
    return scales[static_cast<std::size_t>(std::clamp(index, 0, 3))];
}

inline constexpr std::array<double, 9> kVoltsPerDivision{
    0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0,
};
inline constexpr std::array<double, kTimebaseCount> kSecondsPerDivision{
    20e-9, 50e-9, 100e-9, 200e-9, 500e-9, 1e-6,
    2e-6, 5e-6, 10e-6, 20e-6, 50e-6, 100e-6,
    200e-6, 500e-6, 1e-3, 2e-3, 5e-3, 10e-3,
    20e-3, 50e-3, 100e-3, 200e-3, 500e-3,
};
inline constexpr std::array<double, 10> kSimulationSpectrumSpansHz{
    100e3, 200e3, 500e3, 1e6, 2e6, 5e6, 10e6, 25e6, 50e6, 125e6,
};
inline constexpr std::array<double, 12> kManualSampleRateOptionsHz{
    0.0, 1.0e9, 500e6, 250e6, 100e6, 50e6, 25e6, 10e6, 5e6, 1e6, 500e3, 100e3,
};
/* Offline FFT sampling rate: span-coupled DDC/FFT model bounded by effective ADC rate.
   Gives true RBW = ENBW * fs_fft / N so 1024/4096/16384 pts scale resolution 4x/16x and
   slowing Timebase / manual sample rate physically lowers Nyquist & narrows RBW. */
inline double offlineSpectrumSampleRateHz(double adcRateHz, double spanHz)
{
    const double desired = std::max(2.0 * spanHz, 20.0e6);
    return std::max(100.0, std::min(adcRateHz, desired));
}
/* Anti-alias CIC-2 DDC decimation factor for deep external captures.
   When deep memory holds >= 2*N samples and fs > 4*spanHz, decimating by D
   zooms all N FFT bins into the requested narrow span while keeping span <= 0.25*fs_eff. */
inline std::size_t externalSpectrumDecimation(std::size_t sampleCount, std::size_t fftSize,
                                              double sampleRateHz, double spanHz)
{
    if(fftSize == 0U || sampleCount < 2U * fftSize || !(sampleRateHz > 0.0) || !(spanHz > 0.0)) {
        return 1U;
    }
    const double minEffectiveFs = 4.0 * spanHz;
    if(sampleRateHz < minEffectiveFs * 2.0) {
        return 1U;
    }
    const std::size_t maxByMem = sampleCount / fftSize;
    const std::size_t wantBySpan = static_cast<std::size_t>(sampleRateHz / minEffectiveFs);
    constexpr std::size_t kMaxDdcDecim = 64U;
    const std::size_t d = std::min(kMaxDdcDecim, std::min(maxByMem, wantBySpan));
    return d >= 2U ? d : 1U;
}
/* HMCAD1511 physical sample rate ladder (1ch <= 1 GSa/s, 2ch <= 500 MSa/s, 3-4ch <= 250 MSa/s). */
inline constexpr std::array<double, 30> kHardwareSampleRatesHz{
    1.0e9, 500e6, 250e6, 200e6, 125e6, 100e6, 50e6, 25e6, 20e6, 10e6,
    5e6, 2.5e6, 2e6, 1e6, 500e3, 250e3, 200e3, 100e3, 50e3, 25e3,
    20e3, 10e3, 5e3, 2.5e3, 2e3, 1e3, 500.0, 250.0, 200.0, 100.0,
};
inline double snapHardwareSampleRateHz(double desiredHz, double maxHz)
{
    const double cap = std::clamp(maxHz, kHardwareSampleRatesHz.back(), kHardwareSampleRatesHz.front());
    const double target = std::clamp(desiredHz, kHardwareSampleRatesHz.back(), cap);
    for(const double rate : kHardwareSampleRatesHz) {
        if(rate <= cap * (1.0 + 1e-9) && rate <= target * (1.0 + 1e-9)) {
            return rate;
        }
    }
    return kHardwareSampleRatesHz.back();
}
inline constexpr double kSimulationSamplesPerDivision = 250;
inline constexpr double kSimulationPulseDuty = 0.22;
inline constexpr double kSimulationPulseLow = -0.25;
inline constexpr int kHorizontalDivisions = 10;
inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kTau = 2.0 * kPi;

inline constexpr std::array<std::pair<MenuPage, std::string_view>, 11> kPages{{
    {MenuPage::Vertical, "Vertical"}, {MenuPage::Horizontal, "Horizontal"},
    {MenuPage::Trigger, "Trigger"}, {MenuPage::Acquisition, "Acquisition"},
    {MenuPage::Measurement, "Measurement"}, {MenuPage::Cursor, "Cursor"},
    {MenuPage::Spectrum, "Spectrum"}, {MenuPage::Math, "Math"},
    {MenuPage::Bus, "Bus"}, {MenuPage::Settings, "Settings"}, {MenuPage::SaveRecall, "Save/Recall"},
}};

inline double waveMean(Waveform waveform)
{
    return waveform == Waveform::Pulse ?
        kSimulationPulseDuty + (1.0 - kSimulationPulseDuty) * kSimulationPulseLow : 0.0;
}

inline std::uint32_t channelBit(std::size_t ch)
{
    return std::uint32_t{1} << ch;
}

inline int boundedStep(int index, int steps, int count)
{
    return index + std::clamp(steps, -index, count - 1 - index);
}

inline FixedString<48> sanitizeChannelLabel(std::string_view input)
{
    char buf[49]{};
    std::size_t len = 0U;
    for(const char ch : input) {
        const auto uc = static_cast<unsigned char>(ch);
        if(uc < 0x20U || uc == 0x7FU) {
            continue;
        }
        if(len >= 48U) {
            break;
        }
        buf[len++] = ch;
    }
    /* Drop only an incomplete trailing UTF-8 sequence if truncated at 48 bytes. */
    if(len > 0U && (static_cast<unsigned char>(buf[len - 1U]) & 0x80U) != 0U) {
        std::size_t leadIdx = len - 1U;
        while(leadIdx > 0U && (static_cast<unsigned char>(buf[leadIdx]) & 0xC0U) == 0x80U) {
            --leadIdx;
        }
        const auto lead = static_cast<unsigned char>(buf[leadIdx]);
        const std::size_t expected = ((lead & 0xE0U) == 0xC0U) ? 2U
                                   : (((lead & 0xF0U) == 0xE0U) ? 3U
                                   : (((lead & 0xF8U) == 0xF0U) ? 4U : 1U));
        if(leadIdx + expected > len) {
            len = leadIdx;
        }
    }
    return FixedString<48>(std::string_view(buf, len));
}

} // namespace freescope::scope_model_internal
