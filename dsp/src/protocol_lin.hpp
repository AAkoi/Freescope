#pragma once

#include "protocol_common.hpp"

namespace freescope::dsp {

enum class LinVersion : std::uint8_t { Lin13, Lin2x };

struct LinConfig {
    double baudRate = 19200.0;
    bool autoBaud = true;
    LinVersion version = LinVersion::Lin2x;
    std::uint8_t dataLength = 8; // Response length from the LIN schedule, in bytes.
};

class LinDecoder {
public:
    explicit LinDecoder(LinConfig config = {}) : config_(config) {}
    ProtocolDecodeResult decode(const ProtocolWaveform& waveform, ProtocolEventSpan output, ProtocolEventSink sink = {}) const;

private:
    LinConfig config_;
};

} // namespace freescope::dsp
