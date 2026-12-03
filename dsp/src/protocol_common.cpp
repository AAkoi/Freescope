#include "protocol_common.hpp"

#include <cmath>
#include <limits>

namespace freescope::dsp {

ProtocolSearchResult searchProtocolEvents(Span<const ProtocolEvent> events, std::size_t from,
                                          std::size_t budget, const ProtocolSearchQuery& query)
{
    std::size_t i = from < events.size ? from : events.size;
    for (; i < events.size && budget != 0u; ++i, --budget) {
        const auto& event = events[i];
        if (query.errorMask != 0u && (event.errorFlags & query.errorMask) == 0u) continue;
        if (query.matchType && event.type != query.type) continue;
        if (query.matchAddress) {
            const bool address = event.type == ProtocolEventType::Address ||
                ((event.protocol == ProtocolKind::Can || event.protocol == ProtocolKind::Lin) &&
                 event.type == ProtocolEventType::Frame);
            if (!address || event.id != query.address) continue;
        }
        if (query.matchValue && (event.value & query.valueMask) != (query.value & query.valueMask)) continue;
        return {&event, i + 1u};
    }
    return {nullptr, i};
}

namespace protocol_detail {

bool validLine(Span<const std::int16_t> line, SlicerConfig config)
{
    return line.data != nullptr && line.size != 0u &&
           line.size <= static_cast<std::uint64_t>(std::numeric_limits<SampleIndex>::max()) &&
           std::isfinite(config.thresholdHigh) && std::isfinite(config.thresholdLow) &&
           config.thresholdLow < config.thresholdHigh;
}

bool validTiming(double period, double samplePoint)
{
    return std::isfinite(period) && period >= 2.0 && period <= 1e12 &&
           samplePoint > 0.0 && samplePoint < 1.0;
}

void Events::push(ProtocolKind protocol, ProtocolEventType type, std::size_t start, std::size_t end,
                  std::uint32_t value, std::uint32_t aux, std::uint32_t id,
                  std::uint8_t dlc, std::uint32_t errors)
{
    result.errorFlags |= errors;
    const ProtocolEvent event{static_cast<SampleIndex>(start), static_cast<SampleIndex>(end),
                              type, protocol, value, aux, id, dlc, errors};
    if (sink_.emit) sink_.emit(sink_.context, event);
    if (!output_.data || result.events.size == output_.size) {
        ++result.droppedEvents;
        return;
    }
    output_[result.events.size] = event;
    result.events = {output_.data, result.events.size + 1u};
}

bool Line::advance()
{
    if (next_ == samples_.size) return false;
    slicer_.push(static_cast<float>(samples_[next_]));
    ++next_;
    return true;
}

bool Line::sample(double position, bool& bit)
{
    if (!(position >= 0.0 && position < static_cast<double>(samples_.size))) return false;
    const auto target = static_cast<std::size_t>(position);
    if (next_ != 0u && target < index()) return false;
    while (next_ <= target) advance();
    bit = level();
    return true;
}

std::size_t shortestPulse(Line line, std::size_t minimum)
{
    if (!line.advance()) return 0;
    bool previous = line.level();
    bool haveEdge = false;
    std::size_t start = 0;
    std::size_t shortest = 0;
    while (line.advance()) {
        if (line.level() == previous) continue;
        const auto length = line.index() - start;
        if (haveEdge && length >= minimum && (shortest == 0u || length < shortest)) shortest = length;
        previous = line.level();
        haveEdge = true;
        start = line.index();
    }
    return shortest;
}

std::uint32_t appendBit(std::uint32_t value, bool bit, unsigned index, BitOrder order)
{
    const auto digit = static_cast<std::uint32_t>(bit);
    if (order == BitOrder::MsbFirst) return (value << 1u) | digit;
    return value | (digit << index);
}

bool seekFalling(Line& line)
{
    bool previous = line.level();
    while (line.advance()) {
        if (previous && !line.level()) return true;
        previous = line.level();
    }
    return false;
}

bool readSerialByte(Line& line, std::size_t start, double period, std::uint8_t& value,
                    std::uint32_t& errors)
{
    const double origin = static_cast<double>(start);
    bool bit = false;
    value = 0;
    for (unsigned i = 0; i < 10u; ++i) {
        if (!line.sample(origin + (static_cast<double>(i) + 0.5) * period, bit)) {
            errors |= FramingError;
            return false;
        }
        if (i == 0u || i == 9u) {
            if (bit != (i == 9u)) errors |= FramingError;
        } else if (bit) {
            value = static_cast<std::uint8_t>(value | (1u << (i - 1u)));
        }
    }
    return true;
}

} // namespace protocol_detail
} // namespace freescope::dsp
