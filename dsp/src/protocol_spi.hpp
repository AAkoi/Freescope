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

struct SpiDecodeState {
    SchmittSlicer clock;
    SchmittSlicer tx;
    SchmittSlicer rx;
    SchmittSlicer select;
    std::size_t next = 0;
    std::size_t start = 0;
    std::size_t lastEdge = 0;
    std::uint32_t sent = 0;
    std::uint32_t received = 0;
    unsigned bits = 0;
    bool selected = false;
    bool leadingSeen = false;
};

class SpiDecoder {
public:
    explicit SpiDecoder(SpiConfig config = {}) : config_(config) {}
    ProtocolDecodeResult decode(Span<const std::int16_t> clk, Span<const std::int16_t> mosi,
                                Span<const std::int16_t> miso, Span<const std::int16_t> cs,
                                ProtocolEventSpan output, ProtocolEventSink sink = {}) const;
    // Each step receives the next contiguous slice. Event offsets are relative
    // to the first slice. Set final only at the capture boundary.
    ProtocolDecodeResult step(SpiDecodeState& state, Span<const std::int16_t> clk,
        Span<const std::int16_t> mosi, Span<const std::int16_t> miso, Span<const std::int16_t> cs,
        bool final, ProtocolEventSpan output, ProtocolEventSink sink) const;

private:
    SpiConfig config_;
};

} // namespace freescope::dsp
