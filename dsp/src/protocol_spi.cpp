#include "protocol_spi.hpp"

namespace freescope::dsp {
using namespace protocol_detail;

ProtocolDecodeResult SpiDecoder::decode(Span<const std::int16_t> clk, Span<const std::int16_t> mosi,
                                        Span<const std::int16_t> miso, Span<const std::int16_t> cs,
                                        ProtocolEventSpan output) const
{
    const bool hasMiso = !miso.empty();
    const bool hasCs = !cs.empty();
    if (config_.mode > 3u || config_.bitsPerWord < 4u || config_.bitsPerWord > 32u ||
        clk.size != mosi.size || !validLine(clk, config_.clock) || !validLine(mosi, config_.mosi) ||
        (hasMiso && (miso.size != clk.size || !validLine(miso, config_.miso))) ||
        (hasCs && (cs.size != clk.size || !validLine(cs, config_.cs)))) return {};
    Line clock(clk, config_.clock), tx(mosi, config_.mosi), rx(miso, config_.miso), select(cs, config_.cs);
    Events events(output);
    const bool idleClock = (config_.mode & 2u) != 0u;
    const bool trailing = (config_.mode & 1u) != 0u;
    clock.advance();
    tx.advance();
    rx.advance();
    select.advance();
    bool previousClock = clock.level();
    bool selected = !hasCs || select.level() == config_.csActiveHigh;
    bool leadingSeen = false;
    unsigned bits = 0;
    std::uint32_t sent = 0, received = 0;
    std::size_t start = 0, lastEdge = 0;
    const auto emit = [&](ProtocolEventType type, std::size_t end, std::uint32_t errors) {
        events.push(ProtocolKind::Spi, type, start, end, sent, received, 0,
                    static_cast<std::uint8_t>(bits), errors);
        sent = received = 0;
        bits = 0;
    };
    while (clock.advance()) {
        tx.advance();
        rx.advance();
        select.advance();
        const auto i = clock.index();
        const bool active = !hasCs || select.level() == config_.csActiveHigh;
        const bool edge = clock.level() != previousClock;
        if (bits != 0u) {
            if (!active) {
                emit(ProtocolEventType::Error, i, IncompleteWordError | CsAbortError);
            } else if (!hasCs && config_.idleTimeoutSamples != 0u &&
                       i - lastEdge >= config_.idleTimeoutSamples) {
                emit(ProtocolEventType::Error, i, IncompleteWordError);
            }
        }
        if (!active || !selected) leadingSeen = false;
        if (active && edge) {
            lastEdge = i;
            const bool leading = clock.level() != idleClock;
            if (leading) leadingSeen = true;
            if ((leading || leadingSeen) && leading != trailing) {
                if (bits == 0u) start = i;
                sent = appendBit(sent, tx.level(), bits, config_.bitOrder);
                if (hasMiso) received = appendBit(received, rx.level(), bits, config_.bitOrder);
                ++bits;
                if (bits == config_.bitsPerWord) emit(ProtocolEventType::Word, i, ProtocolErrorNone);
            }
            if (!leading) leadingSeen = false;
        }
        selected = active;
        previousClock = clock.level();
    }
    if (bits != 0u) emit(ProtocolEventType::Error, clk.size - 1u, IncompleteWordError);
    return events.result;
}

} // namespace freescope::dsp
