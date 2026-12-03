#include "scope_model.hpp"

#include "protocol_can.hpp"
#include "protocol_i2c.hpp"
#include "protocol_lin.hpp"
#include "protocol_spi.hpp"
#include "protocol_uart.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace freescope {
namespace {
using namespace dsp;

constexpr std::array<std::string_view, 5> kProtocolNames{"UART", "I2C", "SPI", "CAN", "LIN"};

struct DemoWave {
    static constexpr std::size_t kSamplesPerBit = 16;
    std::array<std::array<std::int16_t, 2800>, 3> lines{};
    std::size_t size = 0;

    constexpr void level(bool first, bool second = true, bool third = true,
                         std::size_t duration = kSamplesPerBit)
    {
        for(std::size_t i = 0; i < duration; ++i, ++size) {
            lines[0][size] = first ? 8192 : -8192;
            lines[1][size] = second ? 8192 : -8192;
            lines[2][size] = third ? 8192 : -8192;
        }
    }

    constexpr void serial(unsigned byte, bool stop = true, bool lsbFirst = true)
    {
        level(false);
        for(unsigned bit = 0; bit < 8; ++bit) {
            level(((byte >> (lsbFirst ? bit : 7u - bit)) & 1u) != 0u);
        }
        level(stop);
        level(true);
    }
};

constexpr DemoWave makeUartDemo(bool lsbFirst)
{
    DemoWave wave;
    wave.level(true);
    wave.serial(0x55, true, lsbFirst);
    wave.serial(0xa6, true, lsbFirst);
    wave.serial(0x3c, false, lsbFirst);
    return wave;
}

constexpr DemoWave makeI2cDemo()
{
    DemoWave wave;
    wave.level(true);
    wave.level(false);
    const auto pulse = [&](bool bit) {
        wave.level(bit, false, true, 8);
        wave.level(bit, true, true, 8);
    };
    for(unsigned byte : {0xa0u, 0x36u}) {
        for(unsigned bit = 0; bit < 8; ++bit) pulse(((byte >> (7u - bit)) & 1u) != 0u);
        pulse(byte == 0x36u);
    }
    wave.level(false, false);
    wave.level(false, true);
    wave.level(true);
    return wave;
}

constexpr DemoWave makeSpiDemo(unsigned mode, bool lsbFirst)
{
    DemoWave wave;
    const bool idle = (mode & 2u) != 0;
    wave.level(idle);
    for(unsigned byte : {0x96u, 0x3cu}) {
        for(unsigned bit = 0; bit < 8; ++bit) {
            const bool value = ((byte >> (lsbFirst ? bit : 7u - bit)) & 1u) != 0;
            wave.level(idle, value, false, 4);
            wave.level(!idle, value, false, 8);
            wave.level(idle, value, false, 4);
        }
    }
    wave.level(idle);
    return wave;
}

constexpr DemoWave makeCanDemo()
{
    DemoWave wave;
    wave.level(true, true, true, 12 * DemoWave::kSamplesPerBit);
    unsigned crc = 0;
    unsigned run = 0;
    bool last = false;
    const auto field = [&](unsigned value, unsigned width, bool crcInput = true) {
        for(unsigned i = width; i != 0; --i) {
            const bool bit = ((value >> (i - 1u)) & 1u) != 0;
            if(crcInput) {
                const bool feedback = ((crc & 0x4000u) != 0) != bit;
                crc = ((crc << 1u) & 0x7fffu) ^ (feedback ? 0x4599u : 0u);
            }
            wave.level(bit, bit);
            run = bit == last ? run + 1 : 1;
            last = bit;
            if(run == 5) {
                last = !last;
                run = 1;
                wave.level(last, last);
            }
        }
    };
    field(0, 1);
    field(0x123, 11);
    field(0, 3);
    field(2, 4);
    field(0x96a5, 16);
    field(crc, 15, false);
    wave.level(true);
    wave.level(false);
    wave.level(true, true, true, 12 * DemoWave::kSamplesPerBit);
    return wave;
}

constexpr DemoWave makeLinDemo(unsigned length)
{
    DemoWave wave;
    wave.level(true);
    wave.level(false, true, true, 14 * DemoWave::kSamplesPerBit);
    wave.level(true);
    wave.serial(0x55);
    constexpr unsigned pid = 0x92;
    wave.serial(pid);
    unsigned sum = pid;
    for(unsigned i = 0; i < length; ++i) {
        const unsigned value = 0x30u + i;
        wave.serial(value);
        sum = (sum + value) % 255u;
    }
    wave.serial(0xffu - sum);
    return wave;
}

const DemoWave& demoWave(const BusConfig& bus)
{
    static constexpr auto uartLsb = makeUartDemo(true);
    static constexpr auto uartMsb = makeUartDemo(false);
    static constexpr auto i2c = makeI2cDemo();
    static constexpr std::array<DemoWave, 8> spi{
        makeSpiDemo(0, false), makeSpiDemo(1, false), makeSpiDemo(2, false), makeSpiDemo(3, false),
        makeSpiDemo(0, true), makeSpiDemo(1, true), makeSpiDemo(2, true), makeSpiDemo(3, true),
    };
    static constexpr auto can = makeCanDemo();
    static constexpr std::array<DemoWave, 8> lin{
        makeLinDemo(1), makeLinDemo(2), makeLinDemo(3), makeLinDemo(4),
        makeLinDemo(5), makeLinDemo(6), makeLinDemo(7), makeLinDemo(8),
    };
    switch(bus.protocol) {
        case ProtocolKind::Uart: return bus.bitOrder == BitOrder::LsbFirst ? uartLsb : uartMsb;
        case ProtocolKind::I2c: return i2c;
        case ProtocolKind::Spi: return spi[(bus.bitOrder == BitOrder::LsbFirst ? 4u : 0u) + (bus.polarity & 3u)];
        case ProtocolKind::Can: return can;
        case ProtocolKind::Lin: return lin[bus.linLength - 1u];
    }
    return uartLsb;
}

bool matches(const ProtocolEvent& event, const BusConfig& config)
{
    switch(config.searchMode) {
        case BusSearchMode::Any: return true;
        case BusSearchMode::Error: return event.errorFlags != 0u;
        case BusSearchMode::ValueOrId:
            switch(event.type) {
                case ProtocolEventType::Address:
                case ProtocolEventType::Frame: return event.id == config.searchValue;
                case ProtocolEventType::Data:
                case ProtocolEventType::Word: return event.value == config.searchValue;
                default: return false;
            }
    }
    return false;
}

double recordTime(const ExternalCaptureView& capture, std::size_t source, SampleIndex sample)
{
    const auto& channel = capture.channels[source];
    if(!std::isfinite(channel.sampleRateHz) || channel.sampleRateHz <= 0.0) return 0.0;
    return (static_cast<double>(channel.firstSample) + static_cast<double>(sample)) /
        channel.sampleRateHz - capture.triggerTimeSeconds;
}

std::size_t indexAt(const ExternalCaptureView& capture, std::size_t source, double seconds)
{
    const auto& channel = capture.channels[source];
    if(!std::isfinite(channel.sampleRateHz) || channel.sampleRateHz <= 0.0) return 0u;
    const double position = (capture.triggerTimeSeconds + seconds) * channel.sampleRateHz -
        static_cast<double>(channel.firstSample);
    return static_cast<std::size_t>(std::clamp(position, 0.0, static_cast<double>(channel.sampleCount)));
}

} // namespace

bool BusConfig::operator==(const BusConfig& other) const
{
    return std::tie(enabled, protocol, sources, thresholdMv, hysteresisMv, baudRate, autoBaud,
                    bitOrder, polarity, samplePoint, displayFormat, searchMode, searchValue, demo,
                    sourceCount, linLength) ==
        std::tie(other.enabled, other.protocol, other.sources, other.thresholdMv, other.hysteresisMv,
                 other.baudRate, other.autoBaud, other.bitOrder, other.polarity, other.samplePoint,
                 other.displayFormat, other.searchMode, other.searchValue, other.demo,
                 other.sourceCount, other.linLength);
}

bool BusConfig::valid() const
{
    return protocol <= ProtocolKind::Lin && bitOrder <= BitOrder::MsbFirst &&
        searchMode <= BusSearchMode::ValueOrId && polarity <= (protocol == ProtocolKind::Spi ? 3u : 1u) &&
        displayFormat <= 1u &&
        sourceCount >= 1u && sourceCount <= sources.size() && linLength >= 1u && linLength <= 8u &&
        std::all_of(sources.begin(), sources.end(), [](std::uint8_t source) { return source < kChannelCount; }) &&
        std::isfinite(thresholdMv) && std::abs(thresholdMv) <= 1000000.0f &&
        hysteresisMv > 0.0f && hysteresisMv <= 1000000.0f && baudRate > 0u && baudRate <= 1000000000u &&
        samplePoint > 0.0f && samplePoint < 1.0f;
}

std::string_view busProtocolName(ProtocolKind protocol)
{
    const auto index = static_cast<std::size_t>(protocol);
    return index < kProtocolNames.size() ? kProtocolNames[index] : std::string_view{};
}

Text32 busEventLabel(const ProtocolEvent& event, std::uint8_t displayFormat)
{
    Text32 label;
    switch(event.type) {
        case ProtocolEventType::Start: label = "START"; break;
        case ProtocolEventType::Stop: label = "STOP"; break;
        case ProtocolEventType::RepeatedStart: label = "RESTART"; break;
        case ProtocolEventType::Break: label = "BREAK"; break;
        case ProtocolEventType::Ack: label = "ACK"; break;
        case ProtocolEventType::Nack: label = "NACK"; break;
        case ProtocolEventType::Error: label = "ERR"; break;
        case ProtocolEventType::Address:
        case ProtocolEventType::Frame:
            label.format(displayFormat == 0 ? "ID %X" : "ID %u", static_cast<unsigned>(event.id));
            if(event.protocol == ProtocolKind::I2c) label.append(event.aux == 0 ? " W" : " R");
            break;
        case ProtocolEventType::Sync: label = "SYNC "; [[fallthrough]];
        case ProtocolEventType::Data:
        case ProtocolEventType::Word: {
            Text16 value;
            value.format(displayFormat == 0 ? "0x%02X" : "%u", static_cast<unsigned>(event.value));
            label.append(value.view());
            break;
        }
    }
    if(event.errorFlags != 0u && event.type != ProtocolEventType::Error && event.type != ProtocolEventType::Nack) {
        label.append(" ERR");
    }
    return label;
}

std::uint32_t busEventColor(const ProtocolEvent& event)
{
    if(event.errorFlags != 0u) return 0xf37676u;
    if(event.type == ProtocolEventType::Ack) return 0x78d99bu;
    if(event.type == ProtocolEventType::Address || event.type == ProtocolEventType::Frame) return 0xafa6ffu;
    return 0x56d8e7u;
}

const BusConfig& ScopeModel::busConfig() const { return settings_.bus; }
const std::array<ProtocolEvent, kBusEventCapacity>& ScopeModel::busEvents() const { return busEvents_; }
std::size_t ScopeModel::busEventCount() const { return busEventCount_; }
std::size_t ScopeModel::busEventPage() const { return busEventPage_; }
std::size_t ScopeModel::busEventPageCount() const
{
    return std::max<std::size_t>(1, (busEventCount_ + kBusEventPageSize - 1) / kBusEventPageSize);
}

bool ScopeModel::configureBus(const BusConfig& config)
{
    if(!config.valid()) return false;
    auto previous = settings_;
    settings_.bus = config;
    commit(std::move(previous));
    return true;
}

void ScopeModel::setBusProtocol(ProtocolKind protocol)
{
    if(protocol > ProtocolKind::Lin || protocol == settings_.bus.protocol) return;
    auto bus = settings_.bus;
    constexpr std::array<std::uint32_t, 5> rates{115200, 100000, 1000000, 500000, 19200};
    bus.protocol = protocol;
    bus.baudRate = rates[static_cast<std::size_t>(protocol)];
    bus.samplePoint = protocol == ProtocolKind::Can ? 0.75f : 0.5f;
    bus.bitOrder = protocol == ProtocolKind::Spi ? BitOrder::MsbFirst : BitOrder::LsbFirst;
    bus.polarity = 0;
    bus.sourceCount = protocol == ProtocolKind::Spi || protocol == ProtocolKind::I2c ? 2 : 1;
    configureBus(bus);
}
void ScopeModel::setBusEventPage(std::size_t page)
{
    page = std::min(page, busEventPageCount() - 1);
    if(page != busEventPage_) {
        busEventPage_ = page;
        markRevisionChanged();
    }
}

ExternalCaptureView ScopeModel::busDemoCapture() const
{
    ExternalCaptureView capture;
    const auto& bus = settings_.bus;
    if(!bus.enabled || !bus.demo) return capture;
    const auto& wave = demoWave(bus);
    const double rate = static_cast<double>(bus.baudRate) * DemoWave::kSamplesPerBit;
    capture.triggerTimeSeconds = static_cast<double>(wave.size) / (2.0 * rate);
    capture.channelCount = kChannelCount;
    capture.revision = 1;
    for(auto& line : capture.channels) line = {wave.lines[2].data(), nullptr, wave.size, 0, rate, 1.0 / 64.0};
    for(std::size_t role = bus.sources.size(); role != 0; --role) {
        capture.channels[bus.sources[role - 1]].samples = wave.lines[role - 1].data();
    }
    return capture;
}

double ScopeModel::busEventTime(SampleIndex sample) const
{
    const auto demo = busDemoCapture();
    const auto& capture = demo.channelCount != 0u ? demo : externalCapture_;
    const auto source = settings_.bus.sources[0];
    if(source >= capture.channelCount) return 0.0;
    const auto count = capture.channels[source].sampleCount;
    if(capture.rollSampleOffset != 0 && count != 0) {
        sample -= static_cast<SampleIndex>(capture.rollSampleOffset % count);
        if(sample < 0) sample += static_cast<SampleIndex>(count);
    }
    return recordTime(capture, source, sample);
}

ProtocolDecodeResult ScopeModel::decodeBus(const ExternalCaptureView& capture, std::size_t first,
                                          std::size_t count, ProtocolEventSink sink,
                                          I2cDecodeState* i2c, SpiDecodeState* spi) const
{
    const auto& bus = settings_.bus;
    const std::size_t needed = bus.protocol == ProtocolKind::I2c || bus.protocol == ProtocolKind::Spi ? 2u : 1u;
    const std::size_t sourceCount = std::max<std::size_t>(needed, bus.sourceCount);
    const auto source = bus.sources[0];
    if(source >= capture.channelCount || count == 0u) return {};
    const auto& primary = capture.channels[source];
    std::array<Span<const std::int16_t>, 3> lines{};
    std::array<SlicerConfig, 3> slicers{};
    for(std::size_t role = 0; role < sourceCount; ++role) {
        if(role >= needed && ((bus.protocol != ProtocolKind::Can && bus.protocol != ProtocolKind::Spi) ||
                              (role == 2 && bus.protocol != ProtocolKind::Spi))) break;
        const auto channel = bus.sources[role];
        if(channel >= capture.channelCount) return {};
        const auto& line = capture.channels[channel];
        if(line.samples == nullptr || !std::isfinite(line.sampleRateHz) || line.sampleRateHz <= 0.0 ||
           !std::isfinite(line.voltsPerCode) || line.voltsPerCode <= 0.0 ||
           line.sampleRateHz != primary.sampleRateHz || line.firstSample != primary.firstSample ||
           first >= line.sampleCount || count > line.sampleCount - first) return {};
        lines[role] = {line.samples + first, count};
        const double gain = 256.0 / line.voltsPerCode;
        const auto threshold = [&](double mv) { return static_cast<float>((mv * 0.001 - line.offsetVolts) * gain); };
        const double half = 0.5 * static_cast<double>(bus.hysteresisMv);
        slicers[role] = {threshold(static_cast<double>(bus.thresholdMv) + half),
                         threshold(static_cast<double>(bus.thresholdMv) - half),
                         bus.protocol != ProtocolKind::Spi && (bus.polarity & 1u) != 0u && !bus.demo};
    }
    const ProtocolWaveform waveform{lines[0], primary.sampleRateHz, slicers[0]};
    const bool final = count == primary.sampleCount - first;
    switch(bus.protocol) {
        case ProtocolKind::Uart: {
            UartConfig cfg;
            cfg.baudRate = bus.baudRate;
            cfg.autoBaud = bus.autoBaud;
            cfg.bitOrder = bus.bitOrder;
            cfg.samplePoint = static_cast<double>(bus.samplePoint);
            return UartDecoder(cfg).decode(waveform, {}, sink);
        }
        case ProtocolKind::I2c: {
            const I2cDecoder decoder({slicers[0], slicers[1]});
            return i2c ? decoder.step(*i2c, lines[0], lines[1], final, {}, sink) :
                decoder.decode(lines[0], lines[1], {}, sink);
        }
        case ProtocolKind::Spi: {
            SpiConfig cfg;
            cfg.mode = bus.polarity;
            cfg.bitOrder = bus.bitOrder;
            cfg.clock = slicers[0];
            cfg.mosi = slicers[1];
            cfg.cs = slicers[2];
            const SpiDecoder decoder(cfg);
            return spi ? decoder.step(*spi, lines[0], lines[1], {}, lines[2], final, {}, sink) :
                decoder.decode(lines[0], lines[1], {}, lines[2], {}, sink);
        }
        case ProtocolKind::Can:
            return CanDecoder({static_cast<double>(bus.baudRate), static_cast<double>(bus.samplePoint), slicers[1]})
                .decode(waveform, {}, lines[1], sink);
        case ProtocolKind::Lin: {
            LinConfig cfg;
            cfg.baudRate = bus.baudRate;
            cfg.autoBaud = bus.autoBaud;
            cfg.dataLength = bus.linLength;
            return LinDecoder(cfg).decode(waveform, {}, sink);
        }
    }
    return {};
}

void ScopeModel::resetBus()
{
    busSearch_ = {};
    busI2cSearch_ = I2cDecodeState();
    busSpiSearch_ = SpiDecodeState();
    busSearchMatch_.reset();
    busSearchExhausted_ = false;
    busCaptureRevision_ = 0;
    busWindowEnd_ = busWindowStart_;
    if(busEventCount_ != 0u) ++busDataRevision_;
    busEventCount_ = 0;
    busEventPage_ = 0;
    ++waveformRevision_;
    busPanSeconds_ = 0.0;
}

void ScopeModel::refreshBusEvents()
{
    const auto demo = busDemoCapture();
    const auto& capture = demo.channelCount != 0u ? demo : externalCapture_;
    const auto source = settings_.bus.sources[0];
    if(source >= capture.channelCount) return;
    const auto& channel = capture.channels[source];
    const auto windowFirst = indexAt(capture, source, busWindowStart_);
    const auto windowLast = indexAt(capture, source, busWindowEnd_);
    const auto context = kBusSearchSamplesPerTick / 4;
    const auto first = windowFirst > context ? windowFirst - context : 0u;
    const auto end = std::min({first + kBusSearchSamplesPerTick, channel.sampleCount, windowLast + context});
    struct Output {
        SampleIndex first;
        SampleIndex windowFirst;
        SampleIndex windowLast;
        std::size_t count = 0;
        std::array<ProtocolEvent, kBusEventCapacity> events{};
    } out{static_cast<SampleIndex>(first), static_cast<SampleIndex>(windowFirst),
          static_cast<SampleIndex>(windowLast)};
    decodeBus(capture, first, end - first, {[](void* contextPtr, const ProtocolEvent& event) {
        auto& state = *static_cast<Output*>(contextPtr);
        auto absolute = event;
        absolute.startSample += state.first;
        absolute.endSample += state.first;
        if(absolute.endSample < state.windowFirst || absolute.startSample > state.windowLast ||
           state.count == kBusEventCapacity) return;
        state.events[state.count++] = absolute;
    }, &out});
    if(busSearchMatch_ && out.count == 0u) out.events[out.count++] = *busSearchMatch_;
    const auto eventEqual = [](const ProtocolEvent& left, const ProtocolEvent& right) {
        return left.startSample == right.startSample && left.endSample == right.endSample &&
               left.type == right.type && left.protocol == right.protocol &&
               left.value == right.value && left.aux == right.aux && left.id == right.id &&
               left.dlc == right.dlc && left.errorFlags == right.errorFlags;
    };
    const auto endEvents = out.events.begin() + out.count;
    if(busEventCount_ == out.count &&
       std::equal(out.events.begin(), endEvents, busEvents_.begin(), eventEqual)) return;
    std::copy(out.events.begin(), endEvents, busEvents_.begin());
    busEventCount_ = out.count;
    busEventPage_ = std::min(busEventPage_, busEventPageCount() - 1u);
    ++busDataRevision_;
}

bool ScopeModel::startBusSearch()
{
    const auto demo = busDemoCapture();
    const auto& capture = demo.channelCount != 0u ? demo : externalCapture_;
    if(!settings_.bus.enabled || settings_.bus.sources[0] >= capture.channelCount || busSearch_.active) return false;
    if(demo.channelCount == 0u && isRunning()) toggleRunning();
    const auto size = capture.channels[settings_.bus.sources[0]].sampleCount;
    if(busCaptureRevision_ != capture.revision || busCaptureSize_ != size || busSearchExhausted_) {
        busSearch_.next = 0;
        busI2cSearch_ = I2cDecodeState();
        busSpiSearch_ = SpiDecodeState();
    }
    busSearchMatch_.reset();
    busSearchExhausted_ = false;
    busSearch_.active = true;
    busCaptureRevision_ = capture.revision;
    busCaptureSize_ = size;
    markRevisionChanged();
    return true;
}

void ScopeModel::tickBus()
{
    if(!settings_.bus.enabled) return;
    const auto demo = busDemoCapture();
    const auto& capture = demo.channelCount != 0u ? demo : externalCapture_;
    const auto source = settings_.bus.sources[0];
    if(source >= capture.channelCount) {
        const bool searchChanged = busSearch_.active || busSearchMatch_ || busSearchExhausted_;
        if(searchChanged || busEventCount_ != 0u) {
            resetBus();
            if(searchChanged) markRevisionChanged();
        }
        return;
    }
    const auto size = capture.channels[source].sampleCount;
    if(capture.revision != busCaptureRevision_ || size != busCaptureSize_) {
        const bool searchChanged = busSearch_.active || busSearchMatch_ || busSearchExhausted_;
        busSearch_ = {};
        busI2cSearch_ = I2cDecodeState();
        busSpiSearch_ = SpiDecodeState();
        busSearchMatch_.reset();
        busSearchExhausted_ = false;
        busCaptureRevision_ = capture.revision;
        busCaptureSize_ = size;
        busWindowEnd_ = busWindowStart_;
        if(busPanSeconds_ != 0.0) {
            busPanSeconds_ = 0.0;
            ++waveformRevision_;
        }
        if(searchChanged) markRevisionChanged();
    }
    if(busSearch_.active) {
        const bool i2c = settings_.bus.protocol == ProtocolKind::I2c;
        const bool spi = settings_.bus.protocol == ProtocolKind::Spi;
        const bool streaming = i2c || spi;
        // Clocked decoders carry transaction state across ticks. For timed
        // frames, reserve context on both sides within the sample budget.
        constexpr std::size_t context = kBusSearchSamplesPerTick / 4;
        const auto begin = i2c ? busI2cSearch_.next : spi ? busSpiSearch_.next :
            busSearch_.next > context ? busSearch_.next - context : 0u;
        const auto end = std::min(size, begin + kBusSearchSamplesPerTick);
        const auto bound = streaming || end == size ? end : end - context;
        struct Search {
            const BusConfig& config;
            SampleIndex offset;
            SampleIndex next;
            SampleIndex bound;
            SampleIndex end;
            bool streaming;
            bool final;
            std::optional<ProtocolEvent>& match;
        } state{settings_.bus, streaming ? 0 : static_cast<SampleIndex>(begin),
                static_cast<SampleIndex>(busSearch_.next), static_cast<SampleIndex>(bound),
                static_cast<SampleIndex>(end), streaming, end == size, busSearchMatch_};
        auto i2cState = busI2cSearch_;
        auto spiState = busSpiSearch_;
        const auto result = decodeBus(capture, begin, end - begin, {[](void* ptr, const ProtocolEvent& event) {
            auto& search = *static_cast<Search*>(ptr);
            const auto first = search.offset + event.startSample;
            const auto last = search.offset + event.endSample;
            const auto position = search.streaming ? last : first;
            if(position < search.next || position >= search.bound ||
               (!search.streaming && !search.final && event.errorFlags != 0u && last == search.end - 1) ||
               !matches(event, search.config)) return;
            if(search.match && position >= (search.streaming ? search.match->endSample :
                                                               search.match->startSample)) return;
            search.match = event;
            search.match->startSample = first;
            search.match->endSample = last;
        }, &state}, i2c ? &i2cState : nullptr, spi ? &spiState : nullptr);
        busSearch_.next = bound;
        if(busSearchMatch_) {
            busSearch_.next = static_cast<std::size_t>(streaming ? busSearchMatch_->endSample :
                                                                  busSearchMatch_->startSample) + 1u;
            busSearch_.active = false;
            busPanSeconds_ += busEventTime(busSearchMatch_->startSample) - screenTime(0.5);
            busEventPage_ = 0;
            busEvents_[0] = *busSearchMatch_;
            busEventCount_ = 1;
            ++waveformRevision_;
            busWindowEnd_ = busWindowStart_;
            markRevisionChanged();
        } else if(bound == size || !result.validInput) {
            busSearch_.active = false;
            busSearchExhausted_ = true;
            markRevisionChanged();
        } else {
            busI2cSearch_ = i2cState;
            busSpiSearch_ = spiState;
        }
        return;
    }
    if(busWindowStart_ != screenTime(0.0) || busWindowEnd_ != screenTime(1.0)) {
        busWindowStart_ = screenTime(0.0);
        busWindowEnd_ = screenTime(1.0);
        refreshBusEvents();
    }
}

} // namespace freescope
