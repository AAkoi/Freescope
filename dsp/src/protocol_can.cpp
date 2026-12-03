#include "protocol_can.hpp"

namespace freescope::dsp {
using namespace protocol_detail;

namespace {

class FrameReader {
public:
    FrameReader(Line& line, Line& transmit, double period, double samplePoint)
        : lastDominant(line.index()), line_(line), transmit_(transmit),
          origin_(static_cast<double>(line.index())), period_(period),
          offset_(period * samplePoint) {}

    bool raw()
    {
        if (failed()) return true;
        // Limit the phase adjustment at a recessive-to-dominant transition
        // to one eighth of the nominal bit period.
        const double window = period_ / 8.0;
        bool synced = false;
        while (static_cast<double>(line_.index() + 1u) <= origin_ + offset_) {
            const bool previous = line_.level();
            if (!line_.advance()) { errors |= FormError; return true; }
            if (!line_.level()) lastDominant = line_.index();
            const double phase = static_cast<double>(line_.index()) - origin_;
            if (!synced && previous && !line_.level() && phase >= -window && phase <= offset_) {
                origin_ += clampValue(phase, -window, window);
                synced = true;
            }
        }
        origin_ += period_;
        return line_.level();
    }

    void finishStuffing()
    {
        if (run_ != 5u || failed()) return;
        const bool stuff = raw();
        if (failed()) return;
        if (stuff == last_) errors |= StuffError;
        last_ = stuff;
        run_ = 1u;
    }

    std::uint32_t field(unsigned width, bool updateCrc = true)
    {
        std::uint32_t value = 0;
        for (unsigned i = 0; i < width && !failed(); ++i) {
            finishStuffing();
            if (failed()) break;
            const bool bit = raw();
            value = (value << 1u) | static_cast<std::uint32_t>(bit);
            run_ = bit == last_ ? run_ + 1u : 1u;
            last_ = bit;
            if (updateCrc) {
                const bool feedback = ((crc >> 14u) != 0u) != bit;
                crc = ((crc << 1u) & 0x7fffu) ^ (feedback ? 0x4599u : 0u);
            }
        }
        return value;
    }

    bool failed() const { return (errors & (StuffError | FormError)) != 0u; }

    void beginArbitration()
    {
        bool sent = true;
        transmitting_ = transmit_.sample(static_cast<double>(line_.index()), sent) && !sent;
    }

    std::uint32_t arbitration(unsigned width)
    {
        std::uint32_t value = 0;
        for (unsigned i = 0; i < width && !failed(); ++i) {
            const auto bit = field(1);
            value = (value << 1u) | bit;
            if (!transmitting_ || failed()) continue;
            bool sent = false;
            if (transmit_.sample(static_cast<double>(line_.index()), sent) && sent && bit == 0u) {
                errors |= ArbitrationLostError;
                transmitting_ = false;
            }
        }
        return value;
    }

    std::uint32_t crc = 0;
    std::uint32_t errors = 0;
    std::size_t lastDominant;

private:
    Line& line_;
    Line& transmit_;
    double origin_;
    double period_;
    double offset_;
    unsigned run_ = 0;
    bool last_ = false;
    bool transmitting_ = false;
};

void skipToIdle(Line& line, std::size_t lastDominant, double period)
{
    const auto idleSamples = 11.0 * period - period / 8.0;
    if (static_cast<double>(line.index() - lastDominant) >= idleSamples - 1.0) return;
    while (line.advance()) {
        if (!line.level()) lastDominant = line.index();
        if (static_cast<double>(line.index() - lastDominant) >= idleSamples - 1.0) return;
    }
}

} // namespace

ProtocolDecodeResult CanDecoder::decode(const ProtocolWaveform& waveform, ProtocolEventSpan output,
                                        Span<const std::int16_t> transmit, ProtocolEventSink sink) const
{
    const double period = waveform.sampleRateHz / config_.bitRate;
    if (!validLine(waveform.samples, waveform.slicer) || !(waveform.sampleRateHz > 0.0) ||
        !validTiming(period, config_.samplePoint) ||
        (!transmit.empty() && (transmit.size != waveform.samples.size ||
                               !validLine(transmit, config_.transmitSlicer)))) return {};
    Line line(waveform.samples, waveform.slicer);
    Line tx(transmit, config_.transmitSlicer);
    Events events(output, sink);
    constexpr auto bus = ProtocolKind::Can;
    events.result.estimatedBaud = config_.bitRate;
    line.advance();
    while (seekFalling(line)) {
        const auto start = line.index();
        FrameReader frame(line, tx, period, config_.samplePoint);
        const auto sof = frame.field(1);
        frame.beginArbitration();
        auto id = frame.arbitration(11);
        const auto rtrOrSrr = frame.arbitration(1);
        const bool extended = frame.arbitration(1) != 0u;
        bool remote = rtrOrSrr != 0u;
        bool reserved = false;
        if (extended) {
            id = (id << 18u) | frame.arbitration(18);
            remote = frame.arbitration(1) != 0u;
            reserved = frame.field(1) != 0u;
        }
        reserved = (frame.field(1) != 0u) || reserved;
        const auto dlc = static_cast<std::uint8_t>(frame.field(4));
        const auto attributes = (extended ? static_cast<std::uint32_t>(CanExtended) : 0u) |
                                (remote ? static_cast<std::uint32_t>(CanRemote) : 0u);
        std::uint32_t payload = 0;
        struct DataByte {
            std::size_t start;
            std::size_t end;
            std::uint32_t value;
        };
        DataByte bytes[8]{};
        const unsigned length = remote ? 0u : (dlc <= 8u ? dlc : 8u);
        for (unsigned i = 0; i < length && !frame.failed(); ++i) {
            frame.finishStuffing();
            const auto first = line.index() + 1u;
            const auto byte = frame.field(8);
            if (frame.failed()) break;
            if (i < 4u) payload = (payload << 8u) | byte;
            bytes[i] = {first, line.index(), byte};
        }
        const auto received = frame.field(15, false);
        frame.finishStuffing();
        if (frame.failed()) {
            events.push(bus, ProtocolEventType::Error, start, line.index(), 0, attributes,
                        id, dlc, frame.errors);
            skipToIdle(line, frame.lastDominant, period);
            continue;
        }
        const bool crcDelimiter = frame.raw();
        const bool nack = frame.raw();
        const bool ackDelimiter = frame.raw();
        bool eof = true;
        for (unsigned i = 0; i < 7u; ++i) eof = frame.raw() && eof;
        const auto end = line.index();
        std::uint32_t errors = frame.errors;
        if (received != frame.crc) errors |= CrcError;
        if (nack && !frame.failed()) errors |= NackError;
        if (sof != 0u || reserved || (extended && rtrOrSrr == 0u) ||
            !crcDelimiter || !ackDelimiter || !eof || dlc > 8u) errors |= FormError;

        for (unsigned i = 0; i < length; ++i) {
            events.push(bus, ProtocolEventType::Data, bytes[i].start, bytes[i].end,
                        bytes[i].value, i, id, 1);
        }
        events.push(bus, ProtocolEventType::Frame, start, end, payload, attributes, id, dlc, errors);
        if ((errors & FormError) != 0u) skipToIdle(line, frame.lastDominant, period);
    }
    return events.result;
}
} // namespace freescope::dsp
