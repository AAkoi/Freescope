#pragma once

#include "protocol_common.hpp"

namespace freescope::dsp {

struct I2cConfig {
    SlicerConfig sda{};
    SlicerConfig scl{};
};

struct I2cDecodeState {
    enum class Field { Header, LowAddress, Payload };
    Field field = Field::Header;
    SchmittSlicer data;
    SchmittSlicer clock;
    std::uint32_t address = 0;
    std::uint32_t tenBitAddress = 0;
    std::uint32_t direction = 0;
    std::uint32_t value = 0;
    std::size_t byteStart = 0;
    std::size_t byteEnd = 0;
    std::size_t transactionStart = 0;
    std::size_t next = 0;
    unsigned bits = 0;
    bool haveTenBitAddress = false;
    bool active = false;
    bool haveHeader = false;
    bool bitClockEnded = false;
};

class I2cDecoder {
public:
    explicit I2cDecoder(I2cConfig config = {}) : config_(config) {}
    ProtocolDecodeResult decode(Span<const std::int16_t> sda, Span<const std::int16_t> scl,
                                ProtocolEventSpan output, ProtocolEventSink sink = {}) const;
    // Each step receives the next contiguous slice. Event offsets are relative
    // to the first slice. Set final only at the capture boundary.
    ProtocolDecodeResult step(I2cDecodeState& state, Span<const std::int16_t> sda,
        Span<const std::int16_t> scl, bool final, ProtocolEventSpan output, ProtocolEventSink sink) const;

private:
    I2cConfig config_;
};

} // namespace freescope::dsp
