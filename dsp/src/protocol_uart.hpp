#pragma once

#include "protocol_common.hpp"

namespace freescope::dsp {

enum class UartParity : std::uint8_t { None, Even, Odd, Mark, Space };
enum class UartStopBits : std::uint8_t { One, OnePointFive, Two };

struct UartConfig {
    double baudRate = 115200.0;
    bool autoBaud = false;
    std::uint8_t dataBits = 8;
    UartParity parity = UartParity::None;
    UartStopBits stopBits = UartStopBits::One;
    bool idleHigh = true;
    BitOrder bitOrder = BitOrder::LsbFirst;
    double samplePoint = 0.5;
    std::size_t minimumPulseSamples = 2; // Reject shorter starts and auto-baud pulse candidates.
};

class UartDecoder {
public:
    explicit UartDecoder(UartConfig config = {}) : config_(config) {}
    ProtocolDecodeResult decode(const ProtocolWaveform& waveform, ProtocolEventSpan output, ProtocolEventSink sink = {}) const;

private:
    UartConfig config_;
};

} // namespace freescope::dsp
