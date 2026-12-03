#pragma once

#include "protocol_types.hpp"

namespace freescope::dsp {

// Pass the returned cursor back to resume. Each call examines at most budget
// events. A cursor equal to events.size marks the end of this span.
ProtocolSearchResult searchProtocolEvents(Span<const ProtocolEvent> events, std::size_t from,
                                          std::size_t budget, const ProtocolSearchQuery& query);

namespace protocol_detail {

bool validLine(Span<const std::int16_t> line, SlicerConfig config);
bool validTiming(double period, double samplePoint);

class Events {
public:
    explicit Events(ProtocolEventSpan output, ProtocolEventSink sink = {})
        : output_(output), sink_(sink) { result.validInput = true; }
    void push(ProtocolKind protocol, ProtocolEventType type, std::size_t start, std::size_t end,
              std::uint32_t value = 0, std::uint32_t aux = 0, std::uint32_t id = 0,
              std::uint8_t dlc = 0, std::uint32_t errors = 0);

    ProtocolDecodeResult result{};

private:
    ProtocolEventSpan output_;
    ProtocolEventSink sink_;
};

// Sequential sampling preserves Schmitt state even between bit centers.
class Line {
public:
    Line(Span<const std::int16_t> samples, SlicerConfig config)
        : samples_(samples), slicer_(config) {}
    bool advance();
    bool sample(double position, bool& bit);
    bool level() const { return slicer_.level(); }
    std::size_t index() const { return next_ - 1u; }
    std::size_t size() const { return samples_.size; }

private:
    Span<const std::int16_t> samples_;
    SchmittSlicer slicer_;
    std::size_t next_ = 0;
};

std::size_t shortestPulse(Line line, std::size_t minimum);
std::uint32_t appendBit(std::uint32_t value, bool bit, unsigned index, BitOrder order);
bool seekFalling(Line& line);
bool readSerialByte(Line& line, std::size_t start, double period, std::uint8_t& value,
                    std::uint32_t& errors);

} // namespace protocol_detail
} // namespace freescope::dsp
