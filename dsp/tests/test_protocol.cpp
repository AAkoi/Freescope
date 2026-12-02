#include "protocol_uart.hpp"
#include "protocol_i2c.hpp"
#include "protocol_spi.hpp"
#include "protocol_can.hpp"
#include "protocol_lin.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <new>

#ifdef _WIN32
#include <malloc.h>
#endif

namespace {
std::size_t allocations = 0;

void* allocate(std::size_t size)
{
    ++allocations;
    if (auto* p = std::malloc(size == 0u ? 1u : size)) return p;
    std::abort();
}

void* allocateAligned(std::size_t size, std::align_val_t alignment)
{
    ++allocations;
    const auto boundary = static_cast<std::size_t>(alignment);
    const auto bytes = size == 0u ? 1u : size;
#ifdef _WIN32
    if (auto* p = _aligned_malloc(bytes, boundary)) return p;
#else
    void* p = nullptr;
    if (posix_memalign(&p, boundary, bytes) == 0) return p;
#endif
    std::abort();
}

void releaseAligned(void* p)
{
#ifdef _WIN32
    _aligned_free(p);
#else
    std::free(p);
#endif
}
}

void* operator new(std::size_t size) { return allocate(size); }
void* operator new[](std::size_t size) { return allocate(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept { return allocate(size); }
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept { return allocate(size); }
void* operator new(std::size_t size, std::align_val_t a) { return allocateAligned(size, a); }
void* operator new[](std::size_t size, std::align_val_t a) { return allocateAligned(size, a); }
void* operator new(std::size_t size, std::align_val_t a, const std::nothrow_t&) noexcept
{ return allocateAligned(size, a); }
void* operator new[](std::size_t size, std::align_val_t a, const std::nothrow_t&) noexcept
{ return allocateAligned(size, a); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { releaseAligned(p); }
void operator delete[](void* p, std::align_val_t) noexcept { releaseAligned(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { releaseAligned(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { releaseAligned(p); }

namespace {
using namespace freescope::dsp;
constexpr std::int16_t high = 2000;
constexpr std::int16_t low = -2000;

struct Signal {
    std::int16_t samples[2048]{};
    std::size_t size = 0;
    void hold(bool bit, unsigned count = 8)
    {
        assert(size + count <= 2048);
        for (unsigned i = 0; i < count; ++i) samples[size++] = bit ? high : low;
    }
    void serial(std::uint32_t value)
    {
        hold(false);
        for (unsigned i = 0; i < 8u; ++i) hold(((value >> i) & 1u) != 0u);
        hold(true);
    }
    Span<const std::int16_t> span() const { return {samples, size}; }
    ProtocolWaveform wave() const { return {span(), 800000.0, {}}; }
};

void testSearchAndSlicing()
{
    SchmittSlicer normal({0.25f, -0.25f, false});
    SchmittSlicer inverted({0.25f, -0.25f, true});
    assert(!normal.push(0.0f) && inverted.push(0.0f));
    assert(normal.push(0.25f) && !inverted.push(0.25f));
    assert(normal.push(-0.24f) && !inverted.push(-0.24f));
    assert(!normal.push(-0.25f) && inverted.push(-0.25f));

    ProtocolEvent events[] = {
        {0, 0, ProtocolEventType::Data, ProtocolKind::Uart, 0x35},
        {1, 2, ProtocolEventType::Address, ProtocolKind::I2c, 0x132, 0, 0x132},
        {3, 4, ProtocolEventType::Frame, ProtocolKind::Can, 0x37, CanExtended, 0x1abcdef, 1, CrcError},
        {5, 6, ProtocolEventType::Frame, ProtocolKind::Can, 0x41, 0, 0x100, 1, NackError}
    };
    const Span<const ProtocolEvent> stream{events, 4};
    ProtocolSearchQuery query;
    query.errorMask = CrcError | NackError;
    auto result = searchProtocolEvents(stream, 0, 2, query);
    assert(!result.event && result.next == 2);
    result = searchProtocolEvents(stream, result.next, 1, query);
    assert(result.event == events + 2 && result.next == 3);
    result = searchProtocolEvents(stream, result.next, 1, query);
    assert(result.event == events + 3 && result.next == 4);
    query = {};
    query.matchAddress = true;
    query.address = 0x1abcdef;
    assert(searchProtocolEvents(stream, 0, 4, query).event == events + 2);
    query.address = 0;
    assert(!searchProtocolEvents(stream, 0, 4, query).event);
    query = {};
    query.matchType = true;
    query.type = ProtocolEventType::Data;
    query.matchValue = true;
    query.value = 0x30;
    query.valueMask = 0xf0;
    assert(searchProtocolEvents(stream, 0, 4, query).event == events);
    assert(searchProtocolEvents(stream, 3, 0, query).next == 3);
    assert(searchProtocolEvents(stream, 9, 8, query).next == 4);
}

void testUart()
{
    Signal signal;
    signal.hold(true);
    signal.serial(0xf3);
    signal.serial(0x00);
    signal.hold(false, 3);
    signal.hold(true);
    UartConfig config;
    config.baudRate = 100000;
    ProtocolEvent events[4]{};
    const auto result = UartDecoder(config).decode(signal.wave(), {events, 4});
    assert(result.validInput && result.events.size == 3 && result.errorFlags == GlitchError);
    assert(events[0].value == 0xf3 && events[0].startSample == 8 && events[0].endSample == 87);
    assert(events[1].value == 0 && events[1].startSample == 88);
    assert(events[2].type == ProtocolEventType::Error && events[2].errorFlags == GlitchError);
    const auto overflow = UartDecoder(config).decode(signal.wave(), {events, 1});
    assert(overflow.events.size == 1 && overflow.droppedEvents == 2 && overflow.errorFlags == GlitchError);
    assert(!UartDecoder(config).decode({}, {events, 4}).validInput);
    config.autoBaud = true;
    config.minimumPulseSamples = 4;
    assert(UartDecoder(config).decode(signal.wave(), {}).estimatedBaud == 100000);
    const std::int16_t constant[]{high, high};
    assert(UartDecoder(config).decode({{constant, 2}, 800000, {}}, {}).errorFlags == AutoBaudError);

    Signal exactBreak;
    exactBreak.hold(true);
    exactBreak.hold(false, 80);
    config.autoBaud = false;
    const auto recovered = UartDecoder(config).decode(exactBreak.wave(), {events, 4});
    assert(recovered.events.size == 1 && events[0].type == ProtocolEventType::Break);
    assert(events[0].startSample == 8 && events[0].endSample == 87);

    Signal delimitedBreak;
    delimitedBreak.hold(true);
    delimitedBreak.hold(false, 80);
    delimitedBreak.hold(true);
    delimitedBreak.serial(0x4d);
    const auto delimited = UartDecoder(config).decode(delimitedBreak.wave(), {events, 4});
    assert(delimited.events.size == 2 && events[0].endSample == 87 && events[1].value == 0x4d);
}

void testI2c()
{
    Signal data, clock;
    const auto hold = [&](bool sda, bool scl) { data.hold(sda); clock.hold(scl); };
    hold(true, true);
    hold(false, true);
    for (unsigned i = 0; i < 9u; ++i) { hold(i == 7u, false); hold(i == 7u, true); }
    hold(false, false);
    hold(false, true);
    hold(true, true);
    ProtocolEvent events[4]{};
    const auto result = I2cDecoder().decode(data.span(), clock.span(), {events, 4});
    assert(result.validInput && result.events.size == 4 && result.errorFlags == 0u);
    assert(events[0].type == ProtocolEventType::Start);
    assert(events[1].type == ProtocolEventType::Address && events[1].id == 0 && events[1].aux == 1);
    assert(events[2].type == ProtocolEventType::Ack);
    assert(events[3].type == ProtocolEventType::Stop);
    assert(!I2cDecoder().decode(data.span(), {clock.samples, 1}, {}).validInput);
}

void testSpi()
{
    const std::int16_t clock[]{low, high, low, high, low, high, low, high, low};
    const std::int16_t tx[]{high, high, low, low, high, high, low, low, low};
    ProtocolEvent events[4]{};
    SpiConfig config;
    config.bitsPerWord = 4;
    const auto result = SpiDecoder(config).decode({clock, 9}, {tx, 9}, {}, {}, {events, 4});
    assert(result.validInput && result.events.size == 1 && events[0].value == 0xau);
    assert(events[0].type == ProtocolEventType::Word && events[0].aux == 0);
    assert(events[0].startSample == 1 && events[0].endSample == 7);
    const auto partial = SpiDecoder(config).decode({clock, 7}, {tx, 7}, {}, {}, {events, 4});
    assert(partial.errorFlags == IncompleteWordError && events[0].dlc == 3);
    config.mode = 4;
    assert(!SpiDecoder(config).decode({clock, 9}, {tx, 9}, {}, {}, {}).validInput);
}

void testCan()
{
    Signal signal;
    signal.hold(true, 24);
    // Standard base ID 0, DLC 0. The CRC of 19 dominant bits is 0.
    bool previous = true;
    unsigned run = 0;
    for (unsigned i = 0; i < 34u; ++i) {
        signal.hold(false);
        run = previous ? 1u : run + 1u;
        previous = false;
        if (run == 5u) { signal.hold(true); previous = true; run = 1; }
    }
    signal.hold(true);
    signal.hold(false);
    signal.hold(true, 88);
    ProtocolEvent events[4]{};
    const auto result = CanDecoder({100000, 0.75}).decode(signal.wave(), {events, 4});
    assert(result.validInput && result.events.size == 1 && result.errorFlags == 0u);
    assert(events[0].type == ProtocolEventType::Frame && events[0].id == 0 && events[0].dlc == 0);
    assert(events[0].startSample == 24);
    assert(!CanDecoder({100000, 1.0}).decode(signal.wave(), {}).validInput);
}

void testLin()
{
    Signal signal;
    signal.hold(true);
    signal.hold(false, 104);
    signal.hold(true);
    signal.serial(0x55);
    signal.serial(0x80); // Protected ID 0.
    signal.serial(0x27);
    signal.serial(0x58); // Enhanced checksum of 0x80 and 0x27.
    ProtocolEvent events[6]{};
    const auto result = LinDecoder({100000, true, LinVersion::Lin2x, 1}).decode(signal.wave(), {events, 6});
    assert(result.validInput && result.events.size == 5 && result.errorFlags == 0u);
    assert(result.estimatedBaud == 100000);
    assert(events[0].type == ProtocolEventType::Break && events[0].endSample == 111);
    assert(events[1].type == ProtocolEventType::Sync && events[1].value == 0x55);
    assert(events[2].type == ProtocolEventType::Address && events[2].value == 0x80);
    assert(events[3].type == ProtocolEventType::Data && events[3].value == 0x27);
    assert(events[4].type == ProtocolEventType::Frame && events[4].value == 0x27);
    const auto truncated = LinDecoder({100000, false, LinVersion::Lin2x, 1})
        .decode({{signal.samples, signal.size - 16}, 800000, {}}, {events, 6});
    assert(truncated.errorFlags == FramingError);
}
}

int main()
{
    const auto before = allocations;
    testSearchAndSlicing();
    testUart();
    testI2c();
    testSpi();
    testCan();
    testLin();
    assert(allocations == before);
    std::printf("6 protocol test groups passed, %zu heap allocations\n", allocations - before);
}
