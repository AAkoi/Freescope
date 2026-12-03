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
inline constexpr std::array<double, 7> kSimulationSpectrumSpansHz{
    100e3, 200e3, 500e3, 1e6, 2e6, 5e6, 10e6,
};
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

} // namespace freescope::scope_model_internal
