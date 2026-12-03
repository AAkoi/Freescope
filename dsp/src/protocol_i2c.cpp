#include "protocol_i2c.hpp"

namespace freescope::dsp {
using namespace protocol_detail;

ProtocolDecodeResult I2cDecoder::decode(Span<const std::int16_t> sda, Span<const std::int16_t> scl,
                                       ProtocolEventSpan output, ProtocolEventSink sink) const
{
    I2cDecodeState state;
    return step(state, sda, scl, true, output, sink);
}

ProtocolDecodeResult I2cDecoder::step(I2cDecodeState& state, Span<const std::int16_t> sda,
                                     Span<const std::int16_t> scl, bool final,
                                     ProtocolEventSpan output, ProtocolEventSink sink) const
{
    if (sda.size != scl.size || !validLine(sda, config_.sda) || !validLine(scl, config_.scl)) return {};
    Events events(output, sink);
    constexpr auto bus = ProtocolKind::I2c;
    using Field = I2cDecodeState::Field;
    auto& [field, data, clock, address, tenBitAddress, direction, value, byteStart, byteEnd,
           transactionStart, next, bits, haveTenBitAddress, active, haveHeader, bitClockEnded] = state;
    if (next == 0u) {
        data = SchmittSlicer(config_.sda);
        clock = SchmittSlicer(config_.scl);
        data.push(static_cast<float>(sda[0]));
        clock.push(static_cast<float>(scl[0]));
    }
    std::size_t sample = next == 0u ? 1u : 0u;
    for (; sample < sda.size; ++sample) {
        const auto i = next + sample;
        const bool previousData = data.level();
        const bool previousClock = clock.level();
        const bool sdaHigh = data.push(static_cast<float>(sda[sample]));
        const bool sclHigh = clock.push(static_cast<float>(scl[sample]));
        if (previousClock && sclHigh && sdaHigh != previousData) {
            if (!sdaHigh) {
                // Raising SCL to set up a repeated START may contribute one
                // provisional bit before SDA falls.
                const auto errors = active && (!haveHeader || bits > 1u || bitClockEnded)
                    ? UnexpectedStartError : ProtocolErrorNone;
                events.push(bus, active ? ProtocolEventType::RepeatedStart : ProtocolEventType::Start,
                            i, i, 0, 0, 0, 0, errors);
                if (!active) transactionStart = i;
                active = true;
                haveHeader = false;
                field = Field::Header;
                address = 0;
            } else if (active) {
                const auto errors = !haveHeader || bits > 1u || bitClockEnded
                    ? FramingError : ProtocolErrorNone;
                events.push(bus, ProtocolEventType::Stop, i, i, 0, 0, address, 0, errors);
                active = false;
                haveTenBitAddress = false;
            }
            bits = 0;
            bitClockEnded = false;
        } else if (active && !previousClock && sclHigh) {
            if (bits < 8u) {
                if (bits == 0u) { byteStart = i; value = 0; }
                value = appendBit(value, sdaHigh, bits, BitOrder::MsbFirst);
                ++bits;
                byteEnd = i;
            } else {
                auto type = ProtocolEventType::Data;
                std::uint32_t aux = 0;
                std::uint32_t errors = 0;
                bool emitField = true;
                if (field == Field::Header) {
                    direction = value & 1u;
                    if ((value & 0xf8u) == 0xf0u) {
                        address = (value & 6u) << 7u;
                        if (direction == 0u) {
                            field = Field::LowAddress;
                            haveTenBitAddress = false;
                            emitField = false; // Emit the full address after its low byte.
                        } else {
                            if (haveTenBitAddress && (tenBitAddress & 0x300u) == address) address = tenBitAddress;
                            else errors |= FramingError;
                            type = ProtocolEventType::Address;
                            field = Field::Payload;
                        }
                    } else {
                        address = value >> 1u;
                        field = Field::Payload;
                        type = ProtocolEventType::Address;
                        haveTenBitAddress = false;
                    }
                } else if (field == Field::LowAddress) {
                    address |= value;
                    tenBitAddress = address;
                    haveTenBitAddress = !sdaHigh;
                    field = Field::Payload;
                    type = ProtocolEventType::Address;
                }
                if (type == ProtocolEventType::Address) {
                    haveHeader = true;
                    aux = direction;
                    events.push(bus, type, byteStart, byteEnd, address, aux, address, 0, errors);
                } else if (emitField) {
                    events.push(bus, type, byteStart, byteEnd, value, direction, address, 1);
                }
                events.push(bus, sdaHigh ? ProtocolEventType::Nack : ProtocolEventType::Ack,
                            i, i, static_cast<std::uint32_t>(!sdaHigh), 0, address, 0,
                            sdaHigh ? NackError : ProtocolErrorNone);
                bits = 0;
                bitClockEnded = false;
            }
        } else if (active && previousClock && !sclHigh && bits != 0u) {
            bitClockEnded = true;
        }
    }
    next += sda.size;
    if (final && active) {
        events.push(bus, ProtocolEventType::Error, transactionStart, next - 1u, 0, 0,
                    address, 0, MissingStopError);
    }
    return events.result;
}

} // namespace freescope::dsp
