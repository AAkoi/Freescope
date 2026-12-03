#pragma once

#include "protocol_common.hpp"

namespace freescope::dsp {

enum CanFrameAttribute : std::uint32_t { CanExtended = 1u, CanRemote = 2u };

struct CanConfig {
    double bitRate = 500000.0;
    double samplePoint = 0.75;
    SlicerConfig transmitSlicer{};
};

class CanDecoder {
public:
    explicit CanDecoder(CanConfig config = {}) : config_(config) {}
    // The sliced signal is low for dominant and high for recessive.
    // An optional synchronized transmitter trace enables arbitration-loss reporting.
    ProtocolDecodeResult decode(const ProtocolWaveform& waveform, ProtocolEventSpan output,
                                Span<const std::int16_t> transmit = {}, ProtocolEventSink sink = {}) const;

private:
    CanConfig config_;
};

} // namespace freescope::dsp
