#pragma once

#include "fsdsp_types.hpp"

namespace freescope::dsp {

enum class SpectrumWindow : std::uint8_t { Rectangular, Hann, Hamming, Blackman, BlackmanHarris4, FlatTop, Kaiser };
enum class SpectrumUnit : std::uint8_t { Vrms, Dbv, Dbm50 };
enum class SpectrumAvgMode : std::uint8_t { Off, Rms, MaxHold, MinHold };

struct WindowInfo {
    double coherentGain = 0.0;
    double enbwBins = 0.0;
    int mainLobeHalfWidth = 0;
};

WindowInfo describeWindow(SpectrumWindow window, std::size_t size);
bool fft(Span<float> real, Span<float> imag);
bool fft(Span<double> real, Span<double> imag);

struct SpectrumView {
    Span<const float> bins; // One-sided tone-calibrated Vrms, including the mean magnitude and Nyquist.
    std::size_t fftSize = 0;
    double binHz = 0.0;
    WindowInfo window;
    SpectrumWindow kind = SpectrumWindow::Rectangular;
};

SpectrumView computeSpectrum(Span<const std::int16_t> samples, VoltScale scale, double sampleRateHz,
                             SpectrumWindow window, Span<float> real, Span<float> imag, Span<float> bins);
SpectrumView computeSpectrum(Span<const std::int16_t> samples, VoltScale scale, double sampleRateHz,
                             SpectrumWindow window, Span<double> real, Span<double> imag, Span<float> bins);

double spectrumValue(double vrms, SpectrumUnit unit);

struct SpectrumPeak {
    std::size_t bin = 0;
    double binOffset = 0.0;
    double frequencyHz = 0.0;
    double vrms = 0.0;
    bool valid = false;
};

// The FlatTop magnitude is deliberately flat, so frequency uses its outer shoulders.
SpectrumPeak findSpectrumPeak(SpectrumView spectrum);

struct SpectralMetrics {
    SpectrumPeak fundamental;
    double snrDb = 0.0;
    double sinadDb = 0.0;
    double thdDb = 0.0;
    double sfdrDb = 0.0;
    double enob = 0.0;
    bool valid = false;
};

// Fundamental inferred from the largest AC tone. Higher harmonics fold at Nyquist.
SpectralMetrics spectralMetrics(SpectrumView spectrum, unsigned highestHarmonic = 5);

struct SpectrumPeakEntry {
    std::size_t bin = 0;
    double binOffset = 0.0;
    double frequencyHz = 0.0;
    double vrms = 0.0;
    double dbv = -140.0;
    unsigned harmonicOrder = 0; // 1 = fundamental, 2..9 = harmonic, 0 = non-harmonic spur
    bool valid = false;
};

struct SpectrumPeakTable {
    SpectrumPeakEntry peaks[8]{};
    std::size_t count = 0;
};

// Finds up to maxPeaks (capped at 8) distinct local maxima separated by the window main lobe,
// sorted descending by amplitude, with sub-bin interpolation and harmonic-order tagging.
SpectrumPeakTable findTopSpectrumPeaks(SpectrumView spectrum, std::size_t maxPeaks = 5,
                                       unsigned highestHarmonic = 9);

// Zero-allocation spectrum averager operating in linear Vrms / power domain.
class SpectrumAverager {
public:
    void reset() noexcept { count_ = 0; lastSize_ = 0; }
    std::uint32_t count() const noexcept { return count_; }
    bool accumulate(Span<const float> currentVrms, Span<float> stateVrms,
                    SpectrumAvgMode mode, std::uint32_t maxAverageCount = 16);

private:
    std::uint32_t count_ = 0;
    std::size_t lastSize_ = 0;
    SpectrumAvgMode lastMode_ = SpectrumAvgMode::Off;
};

} // namespace freescope::dsp
