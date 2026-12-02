#pragma once

#include "scope_model.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace freescope {

constexpr std::size_t kSpectrumDisplayBins = 512;
constexpr std::size_t kSpectrumMaxPeaks = 5;

struct SpectrumPeakSummary {
    double frequencyHz = 0.0;
    double dbv = -140.0;
    double vrms = 0.0;
    double displayFrac = 0.0;       // 0..1 horizontal fraction across visible span
    std::uint8_t harmonicOrder = 0; // 1 = H1 (fundamental), 2..9 = H2..H9, 0 = spur
    bool valid = false;
};

struct SpectrumAnalysisResult {
    std::array<float, kSpectrumDisplayBins> displayDbv{}; // max-hold decimated across visible span
    std::size_t displayCount = 0;
    std::size_t fftSize = kFftSize;
    std::size_t sourceChannel = 0;
    double sampleRateHz = 0.0;
    double binHz = 0.0;
    double rbwHz = 0.0;
    double maxShownHz = 0.0;
    double enbwBins = 1.5;
    double coherentGain = 0.5;
    double fundHz = 0.0;
    double fundDbv = -140.0;
    double thdDb = -140.0;
    double thdPct = 0.0;
    double snrDb = 0.0;
    double sinadDb = 0.0;
    double sfdrDb = 0.0;
    double enob = 0.0;
    std::uint32_t averageCount = 0;
    std::array<SpectrumPeakSummary, kSpectrumMaxPeaks> peaks{};
    std::size_t peakCount = 0;
    bool metricsValid = false;
    bool valid = false;
};

// Backward-compatible 1024-point dBV magnitude API.
bool calculateFft(const ScopeModel& model, double* bins, std::size_t capacity, SpectrumAxis& axis);

// Unified high-precision spectrum analysis (1024/4096/16384 pts, 7 windows incl. Kaiser,
// RMS/MaxHold/MinHold averaging, sub-bin peak interpolation, Top-5 harmonic peaks,
// THD/SNR/SINAD/SFDR/ENOB, and max-hold 512-bin display projection).
bool calculateSpectrumAnalysis(const ScopeModel& model, SpectrumAnalysisResult& out);

// Window ENBW (in bins) helper for live RBW readout without running an FFT.
double spectrumWindowEnbwBins(SpectrumWindow window, std::size_t fftSize);

} // namespace freescope
