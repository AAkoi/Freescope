#include "protocol_uart.hpp"

#include <cmath>

namespace freescope::dsp {
using namespace protocol_detail;

ProtocolDecodeResult UartDecoder::decode(const ProtocolWaveform& waveform, ProtocolEventSpan output, ProtocolEventSink sink) const
{
    auto slicer = waveform.slicer;
    slicer.inverted = slicer.inverted != !config_.idleHigh;
    if (!validLine(waveform.samples, slicer) || !std::isfinite(waveform.sampleRateHz) ||
        waveform.sampleRateHz <= 0.0 ||
        config_.dataBits < 5u || config_.dataBits > 9u ||
        config_.parity > UartParity::Space || config_.stopBits > UartStopBits::Two) return {};

    Line line(waveform.samples, slicer);
    Events events(output, sink);
    double period = waveform.sampleRateHz / config_.baudRate;
    if (config_.autoBaud) period = static_cast<double>(shortestPulse(line, config_.minimumPulseSamples));
    if (!validTiming(period, config_.samplePoint)) {
        if (config_.autoBaud) events.result.errorFlags = AutoBaudError;
        else events.result.validInput = false;
        return events.result;
    }
    events.result.estimatedBaud = waveform.sampleRateHz / period;
    const bool hasParity = config_.parity != UartParity::None;
    const unsigned stopIndex = 1u + config_.dataBits + static_cast<unsigned>(hasParity);
    const double stopLength = 1.0 + 0.5 * static_cast<double>(config_.stopBits);
    const double frameLength = static_cast<double>(stopIndex) + stopLength;
    line.advance();
    bool initialLow = !line.level();
    bool pendingStart = false;
    while (initialLow || pendingStart || seekFalling(line)) {
        const bool partial = initialLow;
        initialLow = false;
        pendingStart = false;
        const auto start = line.index();
        const double origin = static_cast<double>(start);
        const double endPosition = origin + frameLength * period;
        const auto last = line.size() - 1u;
        const auto end = endPosition >= static_cast<double>(line.size())
            ? last : static_cast<std::size_t>(endPosition - 1.0);
        std::uint32_t value = 0;
        std::uint32_t errors = 0;
        bool parity = false;
        bool bit = false;

        // The first run ends at the first high sample or the capture boundary.
        Line run = line;
        while (!run.level() && run.advance()) {}
        const auto runEnd = run.index() + static_cast<std::size_t>(!run.level());
        if (static_cast<double>(runEnd - start) >= frameLength * period) {
            events.push(ProtocolKind::Uart, ProtocolEventType::Break, start, runEnd - 1u,
                        0, 0, 0, 0, BreakError);
            line = run;
            continue;
        }
        if (partial) { line = run; continue; }

        const auto sample = [&](double offset) {
            if (line.sample(origin + offset * period, bit)) return true;
            errors |= FramingError;
            return false;
        };
        if (run.level() && (runEnd - start < config_.minimumPulseSamples ||
                           static_cast<double>(runEnd - start) <= config_.samplePoint * period)) {
            events.push(ProtocolKind::Uart, ProtocolEventType::Error, start, runEnd - 1u,
                        0, 0, 0, 0, GlitchError);
            line = run;
            continue;
        }
        for (unsigned i = 0; i < config_.dataBits; ++i) {
            if (!sample(1.0 + static_cast<double>(i) + config_.samplePoint)) break;
            value = appendBit(value, bit, i, config_.bitOrder);
            parity = parity != bit;
        }
        if (hasParity && sample(static_cast<double>(stopIndex - 1u) + config_.samplePoint)) {
            const bool expected = config_.parity == UartParity::Mark ||
                (config_.parity == UartParity::Even && parity) ||
                (config_.parity == UartParity::Odd && !parity);
            if (bit != expected) errors |= ParityError;
        }
        const bool stopHigh = sample(static_cast<double>(stopIndex) + config_.samplePoint) && bit;
        if (!stopHigh) errors |= FramingError;
        const Line firstStop = line;
        if (stopLength > 1.0 && stopHigh &&
            sample(static_cast<double>(stopIndex) + 1.0 + (stopLength - 1.0) * config_.samplePoint) && !bit) {
            errors |= FramingError;
            // Resume from the falling edge, which may start the next character.
            line = firstStop;
            pendingStart = seekFalling(line);
        }
        events.push(ProtocolKind::Uart, ProtocolEventType::Data, start, end, value, 0, 0,
                    config_.dataBits, errors);
    }
    return events.result;
}

} // namespace freescope::dsp
