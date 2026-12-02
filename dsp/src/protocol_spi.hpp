#pragma once

#include "protocol_common.hpp"

namespace freescope::dsp {

struct SpiConfig {
    std::uint8_t mode = 0;
    bool csActiveHigh = false;
    std::size_t idleTimeoutSamples = 0; // Zero disables timeout for captures without CS.
    std::uint8_t bitsPerWord = 8;
    BitOrder bitOrder = BitOrder::MsbFirst;
    SlicerConfig clock{}, mosi{}, miso{}, cs{};
};

class SpiDecoder {
public:
    explicit SpiDecoder(SpiConfig config = {}) : config_(config) {}
    ProtocolDecodeResult decode(Span<const std::int16_t> clk, Span<const std::int16_t> mosi,
                                Span<const std::int16_t> miso, Span<const std::int16_t> cs,
                                ProtocolEventSpan output) const;

private:
    SpiConfig config_;
};

} // namespace freescope::dsp
