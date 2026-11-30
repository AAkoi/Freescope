#pragma once

#include "fsdsp_types.hpp"

namespace freescope::dsp {

struct SampleViewport {
    double left = -0.5;
    double right = 0.5;
    double subSampleOffset = 0.0; // Added to viewport coordinates to look up input samples.
};

struct DisplayColumn {
    std::int16_t min = 0;
    std::int16_t max = 0;
    bool valid = false;
};

// Paired input accepts either a single trace or an existing min/max envelope.
bool decimateMinMax(Span<const std::int16_t> minimum, Span<const std::int16_t> maximum,
                    SampleViewport view, Span<DisplayColumn> columns);

enum class SincWindow : std::uint8_t { Blackman, Lanczos };

// Pixel centers are reconstructed in Q8.8 code units. Ends are extended by their endpoint.
bool reconstructSinc(Span<const std::int16_t> samples, SampleViewport view, Span<float> pixels,
                      unsigned taps = 8, SincWindow window = SincWindow::Lanczos);

bool addPersistenceHit(Span<std::uint16_t> hits, std::size_t index, std::uint16_t amount);
// Q0.16, with 65536 representing unity. Floors each step so faint hits eventually clear.
void decayPersistence(Span<std::uint16_t> hits, std::uint32_t retentionQ16);

} // namespace freescope::dsp
