#pragma once

#include "protocol_common.hpp"

namespace freescope::dsp {

struct I2cConfig {
    SlicerConfig sda{};
    SlicerConfig scl{};
};

class I2cDecoder {
public:
    explicit I2cDecoder(I2cConfig config = {}) : config_(config) {}
    ProtocolDecodeResult decode(Span<const std::int16_t> sda, Span<const std::int16_t> scl,
                                ProtocolEventSpan output) const;

private:
    I2cConfig config_;
};

} // namespace freescope::dsp
