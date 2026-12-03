#include "protocol_spi.hpp"

namespace freescope::dsp {
using namespace protocol_detail;

ProtocolDecodeResult SpiDecoder::decode(Span<const std::int16_t> clk, Span<const std::int16_t> mosi,
                                        Span<const std::int16_t> miso, Span<const std::int16_t> cs,
                                        ProtocolEventSpan output, ProtocolEventSink sink) const
{
    SpiDecodeState state;
    return step(state, clk, mosi, miso, cs, true, output, sink);
}

ProtocolDecodeResult SpiDecoder::step(SpiDecodeState& state, Span<const std::int16_t> clk,
                                      Span<const std::int16_t> mosi, Span<const std::int16_t> miso,
                                      Span<const std::int16_t> cs, bool final, ProtocolEventSpan output,
                                      ProtocolEventSink sink) const
{
    const bool hasMiso = !miso.empty();
    const bool hasCs = !cs.empty();
    if (config_.mode > 3u || config_.bitsPerWord < 4u || config_.bitsPerWord > 32u ||
        clk.size != mosi.size || !validLine(clk, config_.clock) || !validLine(mosi, config_.mosi) ||
        (hasMiso && (miso.size != clk.size || !validLine(miso, config_.miso))) ||
        (hasCs && (cs.size != clk.size || !validLine(cs, config_.cs)))) return {};
    Events events(output, sink);
    const bool idleClock = (config_.mode & 2u) != 0u;
    const bool trailing = (config_.mode & 1u) != 0u;
    auto& [clock, tx, rx, select, next, start, lastEdge, sent, received, bits, selected, leadingSeen] = state;
    if (next == 0u) {
        clock = SchmittSlicer(config_.clock);
        tx = SchmittSlicer(config_.mosi);
        rx = SchmittSlicer(config_.miso);
        select = SchmittSlicer(config_.cs);
        clock.push(static_cast<float>(clk[0]));
        tx.push(static_cast<float>(mosi[0]));
        if (hasMiso) rx.push(static_cast<float>(miso[0]));
        if (hasCs) select.push(static_cast<float>(cs[0]));
        selected = !hasCs || select.level() == config_.csActiveHigh;
    }
    const auto emit = [&](ProtocolEventType type, std::size_t end, std::uint32_t errors) {
        events.push(ProtocolKind::Spi, type, start, end, sent, received, 0,
                    static_cast<std::uint8_t>(bits), errors);
        sent = received = 0;
        bits = 0;
    };
    std::size_t sample = next == 0u ? 1u : 0u;
    for (; sample < clk.size; ++sample) {
        const auto i = next + sample;
        const bool previousClock = clock.level();
        const bool clockLevel = clock.push(static_cast<float>(clk[sample]));
        tx.push(static_cast<float>(mosi[sample]));
        if (hasMiso) rx.push(static_cast<float>(miso[sample]));
        if (hasCs) select.push(static_cast<float>(cs[sample]));
        const bool active = !hasCs || select.level() == config_.csActiveHigh;
        const bool edge = clockLevel != previousClock;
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
            const bool leading = clockLevel != idleClock;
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
    }
    next += clk.size;
    if (final && bits != 0u) emit(ProtocolEventType::Error, next - 1u, IncompleteWordError);
    return events.result;
}

} // namespace freescope::dsp
