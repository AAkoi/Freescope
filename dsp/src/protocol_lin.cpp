#include "protocol_lin.hpp"

namespace freescope::dsp {
using namespace protocol_detail;

namespace {

bool validPid(std::uint32_t pid)
{
    const auto p0 = (pid ^ (pid >> 1u) ^ (pid >> 2u) ^ (pid >> 4u)) & 1u;
    const auto p1 = (~((pid >> 1u) ^ (pid >> 3u) ^ (pid >> 4u) ^ (pid >> 5u))) & 1u;
    return (pid >> 6u) == (p0 | (p1 << 1u));
}

double syncPeriod(Line line, double nominal)
{
    const auto start = line.index();
    auto previous = start;
    for (unsigned i = 0; i < 4u; ++i) {
        if (!seekFalling(line)) return 0.0;
        const double interval = static_cast<double>(line.index() - previous);
        if (interval < 1.4 * nominal || interval > 2.6 * nominal) return 0.0;
        previous = line.index();
    }
    return static_cast<double>(previous - start) / 8.0;
}

} // namespace

ProtocolDecodeResult LinDecoder::decode(const ProtocolWaveform& waveform, ProtocolEventSpan output, ProtocolEventSink sink) const
{
    const double nominal = waveform.sampleRateHz / config_.baudRate;
    if (!validLine(waveform.samples, waveform.slicer) || !(waveform.sampleRateHz > 0.0) ||
        !validTiming(nominal, 0.5) || config_.version > LinVersion::Lin2x ||
        config_.dataLength < 1u || config_.dataLength > 8u) return {};

    Line line(waveform.samples, waveform.slicer);
    Events events(output, sink);
    constexpr auto bus = ProtocolKind::Lin;
    if (!config_.autoBaud) events.result.estimatedBaud = config_.baudRate;
    line.advance();
    bool captureStartsLow = !line.level();
    while (captureStartsLow || seekFalling(line)) {
        captureStartsLow = false;
        const auto start = line.index();
        while (!line.level() && line.advance()) {}
        const auto delimiter = line.index();
        const double run = static_cast<double>(delimiter - start);
        if (run + 1.0 < (config_.autoBaud ? 10.0 : 13.0) * nominal) continue;
        if (!line.level() || !seekFalling(line)) {
            events.push(bus, ProtocolEventType::Error, start, line.index(), 0, 0, 0, 0,
                        SyncError | FramingError);
            break;
        }
        const auto syncStart = line.index();
        double period = config_.autoBaud ? syncPeriod(line, nominal) : nominal;
        std::uint32_t errors = 0;
        if (!validTiming(period, 0.5)) {
            errors |= AutoBaudError | SyncError;
            period = nominal;
        }
        // Allow one sample for quantized threshold crossings and rate recovery.
        if (run + 1.0 < 13.0 * period) {
            if (run + 1.0 < 13.0 * nominal) continue;
            errors |= SyncError;
        }
        if (static_cast<double>(syncStart - delimiter) + 1.0 < period) errors |= FramingError;
        events.push(bus, ProtocolEventType::Break, start, delimiter - 1u);
        std::uint8_t sync = 0;
        std::uint32_t syncErrors = 0;
        const bool syncComplete = readSerialByte(line, syncStart, period, sync, syncErrors);
        if (sync != 0x55u || syncErrors != 0u) errors |= SyncError;
        errors |= syncErrors;
        events.push(bus, ProtocolEventType::Sync, syncStart, line.index(), sync, 0, 0, 0, errors);
        if (!syncComplete || (errors & SyncError) != 0u) continue;
        events.result.estimatedBaud = waveform.sampleRateHz / period;

        if (!seekFalling(line)) {
            events.push(bus, ProtocolEventType::Error, start, line.index(), 0, 0, 0, 0, FramingError);
            break;
        }
        const auto pidStart = line.index();
        std::uint8_t pid = 0;
        std::uint32_t pidErrors = 0;
        const bool pidComplete = readSerialByte(line, pidStart, period, pid, pidErrors);
        const auto id = pid & 0x3fu;
        if (!validPid(pid)) pidErrors |= PidParityError;
        errors |= pidErrors;
        events.push(bus, ProtocolEventType::Address, pidStart, line.index(), pid, 0, id, 0, pidErrors);

        const bool enhanced = config_.version == LinVersion::Lin2x && id != 0x3cu && id != 0x3du;
        unsigned sum = enhanced ? pid : 0u;
        std::uint32_t payload = 0;
        bool complete = pidComplete;
        for (unsigned i = 0; i <= config_.dataLength && complete; ++i) {
            if (!seekFalling(line)) { complete = false; break; }
            const auto byteStart = line.index();
            std::uint8_t byte = 0;
            std::uint32_t byteErrors = 0;
            complete = readSerialByte(line, byteStart, period, byte, byteErrors);
            errors |= byteErrors;
            if (!complete) break;
            if (i == config_.dataLength) {
                if (byte != (0xffu ^ sum)) errors |= ChecksumError;
            } else {
                events.push(bus, ProtocolEventType::Data, byteStart, line.index(), byte, i, id, 1,
                            byteErrors);
                if (i < 4u) payload = (payload << 8u) | byte;
                sum += byte;
                if (sum > 255u) sum -= 255u;
            }
        }
        if (!complete) errors |= FramingError;
        events.push(bus, ProtocolEventType::Frame, start, line.index(), payload, pid, id,
                    config_.dataLength, errors);
    }
    return events.result;
}

} // namespace freescope::dsp
