#pragma once

#include "fsdsp_types.hpp"

namespace freescope::dsp {

enum class ProtocolKind : std::uint8_t { Uart, I2c, Spi, Can, Lin };
enum class ProtocolEventType : std::uint8_t {
    Start, Stop, RepeatedStart, Break, Sync, Address, Data, Ack, Nack, Word, Frame, Error
};

enum ProtocolError : std::uint32_t {
    ProtocolErrorNone = 0u,
    FramingError = 1u << 0,
    ParityError = 1u << 1,
    BreakError = 1u << 2,
    GlitchError = 1u << 3,
    MissingStopError = 1u << 4,
    UnexpectedStartError = 1u << 5,
    IncompleteWordError = 1u << 6,
    CsAbortError = 1u << 7,
    StuffError = 1u << 8,
    CrcError = 1u << 9,
    FormError = 1u << 10,
    NackError = 1u << 11,
    SyncError = 1u << 12,
    PidParityError = 1u << 13,
    ChecksumError = 1u << 14,
    AutoBaudError = 1u << 15,
    ArbitrationLostError = 1u << 16
};

struct ProtocolEvent {
    // Inclusive sample offsets relative to the supplied capture.
    SampleIndex startSample = 0;
    SampleIndex endSample = 0;
    ProtocolEventType type = ProtocolEventType::Error;
    ProtocolKind protocol = ProtocolKind::Uart;
    std::uint32_t value = 0;
    std::uint32_t aux = 0;
    std::uint32_t id = 0;
    std::uint8_t dlc = 0;
    std::uint32_t errorFlags = ProtocolErrorNone;
};

using ProtocolEventSpan = Span<ProtocolEvent>;

struct ProtocolEventSink {
    void (*emit)(void*, const ProtocolEvent&) = nullptr;
    void* context = nullptr;
};

struct ProtocolSearchCursor {
    std::size_t next = 0;
    bool active = false;
};

struct ProtocolDecodeResult {
    // Borrows the populated prefix of the caller's output buffer.
    Span<const ProtocolEvent> events{};
    // Includes errors on events that exceeded output capacity.
    std::uint32_t errorFlags = ProtocolErrorNone;
    double estimatedBaud = 0.0;
    std::size_t droppedEvents = 0;
    bool validInput = false;
};

struct ProtocolSearchQuery {
    bool matchType = false;
    ProtocolEventType type = ProtocolEventType::Data;
    bool matchAddress = false;
    std::uint32_t address = 0;
    bool matchValue = false;
    std::uint32_t value = 0;
    std::uint32_t valueMask = 0xffffffffu;
    std::uint32_t errorMask = 0; // Zero disables error filtering.
};

struct ProtocolSearchResult {
    const ProtocolEvent* event = nullptr;
    std::size_t next = 0;
};

enum class BitOrder : std::uint8_t { LsbFirst, MsbFirst };

struct SlicerConfig {
    float thresholdHigh = 128.0f;
    float thresholdLow = -128.0f;
    bool inverted = false;
};

// Thresholds are in raw Q8.8 units for integer input and in the caller's
// units for float input. Inversion changes the sliced logic level.
class SchmittSlicer {
public:
    explicit SchmittSlicer(SlicerConfig config = {}) : config_(config) {}
    bool push(float sample)
    {
        if (sample >= config_.thresholdHigh) high_ = true;
        else if (sample <= config_.thresholdLow) high_ = false;
        return level();
    }
    bool level() const { return high_ != config_.inverted; }

private:
    SlicerConfig config_;
    bool high_ = false;
};

struct ProtocolWaveform {
    Span<const std::int16_t> samples{};
    double sampleRateHz = 1.0;
    SlicerConfig slicer{};
};

} // namespace freescope::dsp
