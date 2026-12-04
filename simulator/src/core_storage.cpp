#include "scope_model.hpp"
#include "scope_model_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>

namespace freescope {
namespace {

constexpr std::uint8_t kSettingsVersion = 7;
constexpr std::uint32_t kCrcPolynomial = 0xEDB88320U;
constexpr std::array<double, kTimebaseCount> kSerializedTimebases{
    20e-9, 50e-9, 100e-9, 200e-9, 500e-9, 1e-6, 2e-6, 5e-6, 10e-6, 20e-6, 50e-6, 100e-6,
    200e-6, 500e-6, 1e-3, 2e-3, 5e-3, 10e-3, 20e-3, 50e-3, 100e-3, 200e-3, 500e-3,
};

class Writer {
public:
    Writer(std::uint8_t* output, std::size_t capacity) : output_(output), capacity_(capacity) {}

    bool bytes(const void* data, std::size_t size)
    {
        if(size > capacity_ - position_) {
            return false;
        }
        std::memcpy(output_ + position_, data, size);
        position_ += size;
        return true;
    }

    template <typename T>
    bool value(const T& item)
    {
        return bytes(&item, sizeof(item));
    }

    std::size_t size() const { return position_; }

private:
    std::uint8_t* output_;
    std::size_t capacity_;
    std::size_t position_ = 0;
};

class Reader {
public:
    Reader(const std::uint8_t* input, std::size_t size) : input_(input), size_(size) {}

    bool bytes(void* data, std::size_t size)
    {
        if(size > size_ - position_) {
            return false;
        }
        std::memcpy(data, input_ + position_, size);
        position_ += size;
        return true;
    }

    template <typename T>
    bool value(T& item)
    {
        return bytes(&item, sizeof(item));
    }

    std::size_t position() const { return position_; }

private:
    const std::uint8_t* input_;
    std::size_t size_;
    std::size_t position_ = 0;
};

std::uint32_t crc32(const std::uint8_t* data, std::size_t size)
{
    std::uint32_t crc = 0xFFFFFFFFU;
    for(std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for(int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = static_cast<std::uint32_t>(-
                static_cast<std::int32_t>(crc & 1U));
            crc = (crc >> 1U) ^ (kCrcPolynomial & mask);
        }
    }
    return ~crc;
}

bool writeString(Writer& writer, std::string_view value)
{
    const auto size = static_cast<std::uint8_t>(value.size());
    return writer.value(size) && writer.bytes(value.data(), size);
}

bool writeSize(Writer& writer, std::size_t value)
{
    if(value > std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    return writer.value(static_cast<std::uint32_t>(value));
}

bool readSize(Reader& reader, std::size_t& value)
{
    std::uint32_t stored = 0;
    if(!reader.value(stored)) {
        return false;
    }
    value = static_cast<std::size_t>(stored);
    return true;
}

template <std::size_t N>
bool readString(Reader& reader, FixedString<N>& value)
{
    std::uint8_t size = 0;
    if(!reader.value(size) || size > FixedString<N>::capacity()) {
        return false;
    }
    char data[64]{};
    if(!reader.bytes(data, size)) {
        return false;
    }
    value.assign(std::string_view(data, size));
    return true;
}

bool writeBus(Writer& writer, const BusConfig& bus)
{
    const auto flags = static_cast<std::uint8_t>((bus.enabled ? 1u : 0u) |
        (bus.autoBaud ? 2u : 0u) | (bus.demo ? 4u : 0u));
    return writer.value(flags) && writer.value(bus.protocol) &&
        writer.bytes(bus.sources.data(), bus.sources.size()) && writer.value(bus.thresholdMv) &&
        writer.value(bus.hysteresisMv) && writer.value(bus.baudRate) && writer.value(bus.bitOrder) &&
        writer.value(bus.polarity) && writer.value(bus.samplePoint) && writer.value(bus.displayFormat) &&
        writer.value(bus.searchMode) && writer.value(bus.searchValue) && writer.value(bus.sourceCount) &&
        writer.value(bus.linLength);
}

bool readBus(Reader& reader, BusConfig& bus)
{
    std::uint8_t flags = 0;
    if(!reader.value(flags) || flags > 7u || !reader.value(bus.protocol) ||
       !reader.bytes(bus.sources.data(), bus.sources.size()) || !reader.value(bus.thresholdMv) ||
       !reader.value(bus.hysteresisMv) || !reader.value(bus.baudRate) || !reader.value(bus.bitOrder) ||
       !reader.value(bus.polarity) || !reader.value(bus.samplePoint) || !reader.value(bus.displayFormat) ||
       !reader.value(bus.searchMode) || !reader.value(bus.searchValue) || !reader.value(bus.sourceCount) ||
       !reader.value(bus.linLength)) return false;
    bus.enabled = (flags & 1u) != 0u;
    bus.autoBaud = (flags & 2u) != 0u;
    bus.demo = (flags & 4u) != 0u;
    return bus.valid();
}

} // namespace

std::size_t ScopeModel::encodeSettingsSnapshot(const Settings& snapshot, std::uint8_t* buffer,
                                               std::size_t capacity) const
{
    Writer writer(buffer, capacity);
    const auto writeBool = [&writer](bool value) {
        const std::uint8_t stored = value ? 1U : 0U;
        return writer.value(stored);
    };
    const auto writeEnum = [&writer](auto value) {
        return writer.value(static_cast<std::uint8_t>(value));
    };
    const auto writeSizeValue = [&writer](std::size_t value) {
        if(value > std::numeric_limits<std::uint32_t>::max()) {
            return false;
        }
        return writer.value(static_cast<std::uint32_t>(value));
    };

    if(!writer.value(kSettingsVersion)) {
        return 0;
    }
    for(const auto& channel : snapshot.channels) {
        if(!writer.value(channel.voltsPerDivision) || !writer.value(channel.offsetDivisions) ||
           !writer.value(channel.peakToPeakVolts) || !writer.value(channel.frequencyHz) ||
           !writer.value(channel.phaseRadians) || !writer.value(channel.scaleIndex) ||
           !writer.value(channel.probeRatioIndex) || !writeBool(channel.enabled) ||
           !writeBool(channel.acCoupled) || !writeBool(channel.terminatedAtFiftyOhms) ||
           !writeBool(channel.bandwidthLimit) || !writer.value(channel.offsetVolts) ||
           !writeBool(channel.invert) || !writeString(writer, channel.label) ||
           !writer.value(channel.skewSeconds) || !writeEnum(channel.coupling) || !writeEnum(channel.bandwidth)) {
            return 0;
        }
    }
    if(!writeEnum(snapshot.captureMode) || !writeBool(snapshot.running) ||
       !writeSizeValue(snapshot.triggerSource) || !writeBool(snapshot.triggerRising) ||
       !writer.value(snapshot.triggerLevel) || !writer.value(snapshot.triggerDelay) ||
       !writer.value(snapshot.triggerHoldoff) || !writer.value(snapshot.timebaseIndex) ||
       !writer.value(snapshot.horizontalPosition) || !writer.value(snapshot.horizontalReference) ||
       !writer.bytes(snapshot.cursorX.data(), sizeof(snapshot.cursorX)) ||
       !writer.bytes(snapshot.cursorY.data(), sizeof(snapshot.cursorY)) ||
       !writer.value(snapshot.spectrumSpanIndex) || !writeEnum(snapshot.spectrumWindow) ||
       !writer.bytes(snapshot.measurementEnabled.data(), sizeof(snapshot.measurementEnabled)) ||
       !writeBool(snapshot.zoom.active) || !writer.value(snapshot.zoom.centerFraction) ||
       !writer.value(snapshot.zoom.widthFraction) || !writer.value(snapshot.zoomTimebaseIndex) ||
       !writeBool(snapshot.historyFrame.has_value())) {
        return 0;
    }
    if(snapshot.historyFrame.has_value() && !writer.value(*snapshot.historyFrame)) {
        return 0;
    }
    if(!writeSizeValue(snapshot.diagramSets.size())) {
        return 0;
    }
    for(std::size_t i = 0; i < snapshot.diagramSets.size(); ++i) {
        const auto& set = snapshot.diagramSets[i];
        if(!writeString(writer, set.name) || !writeEnum(snapshot.diagramArrangements[i]) ||
           !writeSizeValue(set.masks.size())) {
            return 0;
        }
        for(const auto mask : set.masks) {
            if(!writer.value(mask)) {
                return 0;
            }
        }
    }
    if(!writeSizeValue(snapshot.activeDiagramSet) || !writeSizeValue(snapshot.nextDiagramSetNumber) ||
       !writeString(writer, snapshot.language) || !writer.value(snapshot.brightness) ||
       !writer.value(snapshot.presetSlot) || !writeEnum(snapshot.acquisitionMode) ||
       !writeSizeValue(snapshot.averageCount) || !writeEnum(snapshot.triggerType) ||
       !writeEnum(snapshot.triggerSlope) || !writeEnum(snapshot.pulseCondition) ||
       !writer.value(snapshot.pulseWidthSeconds) || !writeBool(snapshot.triggerNoiseReject) ||
       !writeSizeValue(snapshot.measurementResults.size())) {
        return 0;
    }
    for(const auto& item : snapshot.measurementResults) {
        if(!writeSizeValue(item.source) || !writeEnum(item.type) || !writer.value(item.current) ||
           !writer.value(item.mean) || !writer.value(item.minimum) || !writer.value(item.maximum) ||
           !writer.value(item.standardDeviation) || !writer.value(item.count) || !writeBool(item.valid) ||
           !writer.value(item.sumSquaredDelta)) {
            return 0;
        }
    }
    if(!writeSizeValue(snapshot.measurementSource) || !writeEnum(snapshot.measurementType) ||
       !writeBool(snapshot.cursorTrackWaveform) || !writeSizeValue(snapshot.cursorTrackChannel) ||
       !writeBool(snapshot.mathEnabled) || !writeEnum(snapshot.mathOperation) ||
       !writeSizeValue(snapshot.mathSourceA) || !writeSizeValue(snapshot.mathSourceB) ||
       !writer.value(snapshot.display.intensity) || !writeEnum(snapshot.display.persistence) ||
       !writer.value(snapshot.display.gridIntensity) || !writeEnum(snapshot.display.traceStyle) ||
       !writer.value(snapshot.display.backlight) || !writeEnum(snapshot.memoryDepth) ||
       !writeEnum(snapshot.spectrumFftSize) || !writeEnum(snapshot.spectrumAvgMode) ||
       !writer.value(snapshot.triggerUpperLevel) || !writer.value(snapshot.triggerLowerLevel) ||
       !writeBool(snapshot.xyMode) || !writeBool(snapshot.refEnabled) ||
       !writeSizeValue(snapshot.analysis.size())) {
        return 0;
    }
    for(const auto& item : snapshot.analysis) {
        if(!writeEnum(item.kind) || !writeSizeValue(item.index)) {
            return 0;
        }
    }
    if(!writeBus(writer, snapshot.bus)) return 0u;
    if(!writer.value(snapshot.manualSampleRateIndex)) return 0u;
    if(!writer.bytes(snapshot.channelTimebaseIndex.data(), sizeof(snapshot.channelTimebaseIndex))) return 0u;
    return writer.size();
}

bool ScopeModel::decodeSettingsSnapshot(Settings& snapshot, const std::uint8_t* buffer,
                                        std::size_t size) const
{
    Reader reader(buffer, size);
    const auto readBool = [&reader](bool& value) {
        std::uint8_t stored = 0;
        if(!reader.value(stored) || stored > 1U) {
            return false;
        }
        value = stored != 0U;
        return true;
    };
    const auto readEnum = [&reader](auto& value, int maximum) {
        std::uint8_t stored = 0;
        if(!reader.value(stored) || static_cast<int>(stored) > maximum) {
            return false;
        }
        value = static_cast<std::remove_reference_t<decltype(value)>>(stored);
        return true;
    };
    const auto readSizeValue = [&reader](std::size_t& value) {
        std::uint32_t stored = 0;
        if(!reader.value(stored)) {
            return false;
        }
        value = static_cast<std::size_t>(stored);
        return true;
    };

    std::uint8_t version = 0;
    if(!reader.value(version) || version < 1U || version > kSettingsVersion) {
        return false;
    }
    for(auto& channel : snapshot.channels) {
        if(!reader.value(channel.voltsPerDivision) || !reader.value(channel.offsetDivisions) ||
           !reader.value(channel.peakToPeakVolts) || !reader.value(channel.frequencyHz) ||
           !reader.value(channel.phaseRadians) || !reader.value(channel.scaleIndex) ||
           !reader.value(channel.probeRatioIndex) || !readBool(channel.enabled) ||
           !readBool(channel.acCoupled) || !readBool(channel.terminatedAtFiftyOhms) ||
           !readBool(channel.bandwidthLimit) || !reader.value(channel.offsetVolts) ||
           !readBool(channel.invert) || !readString(reader, channel.label) ||
           !reader.value(channel.skewSeconds) || !readEnum(channel.coupling, 2) || !readEnum(channel.bandwidth, 2)) {
            return false;
        }
        channel.label = scope_model_internal::sanitizeChannelLabel(channel.label.view()).view();
    }
    bool hasHistoryFrame = false;
    if(!readEnum(snapshot.captureMode, 2) || !readBool(snapshot.running) ||
       !readSizeValue(snapshot.triggerSource) || !readBool(snapshot.triggerRising) ||
       !reader.value(snapshot.triggerLevel) || !reader.value(snapshot.triggerDelay) ||
       !reader.value(snapshot.triggerHoldoff) || !reader.value(snapshot.timebaseIndex) ||
       !reader.value(snapshot.horizontalPosition) || !reader.value(snapshot.horizontalReference) ||
       !reader.bytes(snapshot.cursorX.data(), sizeof(snapshot.cursorX)) ||
       !reader.bytes(snapshot.cursorY.data(), sizeof(snapshot.cursorY)) ||
       !reader.value(snapshot.spectrumSpanIndex) || !readEnum(snapshot.spectrumWindow, 6) ||
       !reader.bytes(snapshot.measurementEnabled.data(), sizeof(snapshot.measurementEnabled)) ||
       !readBool(snapshot.zoom.active) || !reader.value(snapshot.zoom.centerFraction) ||
       !reader.value(snapshot.zoom.widthFraction) || !reader.value(snapshot.zoomTimebaseIndex) ||
       !readBool(hasHistoryFrame)) {
        return false;
    }
    if(hasHistoryFrame) {
        std::uint64_t frame = 0;
        if(!reader.value(frame)) {
            return false;
        }
        snapshot.historyFrame = frame;
    }
    std::size_t diagramCount = 0;
    if(!readSizeValue(diagramCount) || diagramCount == 0 || diagramCount > kDiagramSetCapacity) {
        return false;
    }
    snapshot.diagramSets.clear();
    snapshot.diagramArrangements.clear();
    for(std::size_t i = 0; i < diagramCount; ++i) {
        DiagramSetState set;
        DiagramArrangement arrangement = DiagramArrangement::Auto;
        FixedString<63> name;
        std::size_t maskCount = 0;
        if(!readString(reader, name) || !readEnum(arrangement, 2) || !readSizeValue(maskCount) ||
           maskCount > kDiagramCapacity) {
            return false;
        }
        set.name = name.view();
        for(std::size_t mask = 0; mask < maskCount; ++mask) {
            std::uint32_t value = 0;
            if(!reader.value(value) || (value & ~((std::uint32_t{1} << kTraceCount) - 1U)) != 0U) {
                return false;
            }
            set.masks.push_back(value);
        }
        snapshot.diagramSets.push_back(set);
        snapshot.diagramArrangements.push_back(arrangement);
    }
    std::size_t measurementCount = 0;
    if(!readSizeValue(snapshot.activeDiagramSet) || !readSizeValue(snapshot.nextDiagramSetNumber) ||
       !readString(reader, snapshot.language) || !reader.value(snapshot.brightness) ||
       !reader.value(snapshot.presetSlot) || !readEnum(snapshot.acquisitionMode, 4) ||
       !readSizeValue(snapshot.averageCount) || !readEnum(snapshot.triggerType, 4) ||
       !readEnum(snapshot.triggerSlope, 2) || !readEnum(snapshot.pulseCondition, 2) ||
       !reader.value(snapshot.pulseWidthSeconds) || !readBool(snapshot.triggerNoiseReject) ||
       !readSizeValue(measurementCount) || measurementCount > kMeasurementCapacity) {
        return false;
    }
    snapshot.measurementResults.clear();
    for(std::size_t i = 0; i < measurementCount; ++i) {
        MeasurementResult item;
        if(!readSizeValue(item.source) || !readEnum(item.type, 11) || !reader.value(item.current) ||
           !reader.value(item.mean) || !reader.value(item.minimum) || !reader.value(item.maximum) ||
           !reader.value(item.standardDeviation) || !reader.value(item.count) || !readBool(item.valid) ||
           !reader.value(item.sumSquaredDelta)) {
            return false;
        }
        snapshot.measurementResults.push_back(item);
    }
    if(!readSizeValue(snapshot.measurementSource) || !readEnum(snapshot.measurementType, 11) ||
       !readBool(snapshot.cursorTrackWaveform) || !readSizeValue(snapshot.cursorTrackChannel) ||
       !readBool(snapshot.mathEnabled) || !readEnum(snapshot.mathOperation, 9) ||
       !readSizeValue(snapshot.mathSourceA) || !readSizeValue(snapshot.mathSourceB) ||
       !reader.value(snapshot.display.intensity) || !readEnum(snapshot.display.persistence, 2) ||
       !reader.value(snapshot.display.gridIntensity) || !readEnum(snapshot.display.traceStyle, 1) ||
       !reader.value(snapshot.display.backlight)) {
        return false;
    }
    if(version >= 2U) {
        if(!readEnum(snapshot.memoryDepth, 4)) {
            return false;
        }
    }
    else {
        snapshot.memoryDepth = MemoryDepth::Auto;
    }
    if(version >= 3U) {
        if(!readEnum(snapshot.spectrumFftSize, 2) || !readEnum(snapshot.spectrumAvgMode, 3)) {
            return false;
        }
    }
    else {
        snapshot.spectrumFftSize = SpectrumFftSize::Pts1024;
        snapshot.spectrumAvgMode = SpectrumAvgMode::Off;
    }
    if(version >= 4U) {
        if(!reader.value(snapshot.triggerUpperLevel) || !reader.value(snapshot.triggerLowerLevel) ||
           !readBool(snapshot.xyMode) || !readBool(snapshot.refEnabled) ||
           !std::isfinite(snapshot.triggerUpperLevel) || !std::isfinite(snapshot.triggerLowerLevel) ||
           snapshot.triggerLowerLevel > snapshot.triggerUpperLevel) {
            return false;
        }
    }
    else {
        snapshot.triggerUpperLevel = 0.25f;
        snapshot.triggerLowerLevel = -0.25f;
        snapshot.xyMode = false;
        snapshot.refEnabled = false;
    }
    std::size_t analysisCount = 0;
    if(!readSizeValue(analysisCount) || analysisCount > kAnalysisCapacity) {
        return false;
    }
    snapshot.analysis.clear();
    for(std::size_t i = 0; i < analysisCount; ++i) {
        AnalysisObject item{};
        if(!readEnum(item.kind, static_cast<int>(AnalysisKind::ConfiguredMeasurement)) || !readSizeValue(item.index)) {
            return false;
        }
        snapshot.analysis.push_back(item);
    }
    if(version >= 5U && reader.position() < size && !readBus(reader, snapshot.bus)) return false;
    if(version >= 6U && reader.position() < size) {
        if(!reader.value(snapshot.manualSampleRateIndex) || snapshot.manualSampleRateIndex >= 12U) {
            return false;
        }
    }
    else {
        snapshot.manualSampleRateIndex = 0U;
    }
    if(version >= 7U && reader.position() < size) {
        if(!reader.bytes(snapshot.channelTimebaseIndex.data(), sizeof(snapshot.channelTimebaseIndex))) {
            return false;
        }
        for(const std::int8_t idx : snapshot.channelTimebaseIndex) {
            if(idx < 0 || static_cast<std::size_t>(idx) >= kSerializedTimebases.size()) {
                return false;
            }
        }
    }
    else {
        snapshot.channelTimebaseIndex.fill(static_cast<std::int8_t>(std::clamp(
            snapshot.timebaseIndex, 0, static_cast<int>(kSerializedTimebases.size()) - 1)));
    }
    if(reader.position() != size || snapshot.activeDiagramSet >= snapshot.diagramSets.size() ||
       snapshot.timebaseIndex < 0 || static_cast<std::size_t>(snapshot.timebaseIndex) >= kSerializedTimebases.size() ||
       snapshot.zoomTimebaseIndex < 0 || static_cast<std::size_t>(snapshot.zoomTimebaseIndex) >= kSerializedTimebases.size() ||
       snapshot.spectrumSpanIndex < 0 || static_cast<std::size_t>(snapshot.spectrumSpanIndex) >= 10U ||
       snapshot.zoom.widthFraction <= 0.0 || snapshot.zoom.widthFraction > 1.0 ||
       snapshot.zoom.centerFraction < 0.0 || snapshot.zoom.centerFraction > 1.0) {
        return false;
    }
    snapshot.zoom.secondsPerDivision = snapshot.zoom.widthFraction *
        kSerializedTimebases[static_cast<std::size_t>(snapshot.timebaseIndex)];
    return snapshot.triggerSource < kChannelCount && snapshot.averageCount >= 2 && snapshot.averageCount <= 64 &&
        snapshot.presetSlot >= 0 && static_cast<std::size_t>(snapshot.presetSlot) < kSettingsSlotCount &&
        snapshot.measurementSource < kTraceCount &&
        (snapshot.measurementSource != kChannelCount || snapshot.mathEnabled) &&
        snapshot.mathSourceA < kChannelCount && snapshot.mathSourceB < kChannelCount &&
        snapshot.cursorTrackChannel < kTraceCount;
}

std::size_t ScopeModel::saveSettings(std::uint8_t* buffer, std::size_t capacity) const
{
    if(buffer == nullptr || capacity < 8) {
        return 0;
    }
    Writer writer(buffer, capacity - sizeof(std::uint32_t));
    if(!writer.value(kSettingsVersion)) {
        return 0;
    }
    const auto writeBool = [&writer](bool value) {
        const std::uint8_t stored = value ? 1U : 0U;
        return writer.value(stored);
    };
    const auto writeEnum = [&writer](auto value) {
        return writer.value(static_cast<std::uint8_t>(value));
    };
    const auto writeDouble = [&writer](double value) {
        return writer.value(value);
    };

    for(const auto& channel : settings_.channels) {
        if(!writeDouble(channel.voltsPerDivision) || !writeDouble(channel.offsetDivisions) ||
           !writeDouble(channel.peakToPeakVolts) || !writeDouble(channel.frequencyHz) ||
           !writeDouble(channel.phaseRadians) || !writer.value(channel.scaleIndex) ||
           !writer.value(channel.probeRatioIndex) || !writeBool(channel.enabled) ||
           !writeBool(channel.acCoupled) || !writeBool(channel.terminatedAtFiftyOhms) ||
           !writeBool(channel.bandwidthLimit) || !writeDouble(channel.offsetVolts) ||
           !writeBool(channel.invert) || !writeString(writer, channel.label) ||
           !writeDouble(channel.skewSeconds) || !writeEnum(channel.coupling) || !writeEnum(channel.bandwidth)) {
            return 0;
        }
    }

    if(!writeEnum(settings_.captureMode) || !writeBool(settings_.running) ||
       !writeSize(writer, settings_.triggerSource) || !writeBool(settings_.triggerRising) ||
       !writeDouble(settings_.triggerLevel) || !writeDouble(settings_.triggerDelay) ||
       !writeDouble(settings_.triggerHoldoff) || !writer.value(settings_.timebaseIndex) ||
       !writeDouble(settings_.horizontalPosition) || !writer.value(settings_.horizontalReference) ||
       !writer.bytes(settings_.cursorX.data(), sizeof(settings_.cursorX)) ||
       !writer.bytes(settings_.cursorY.data(), sizeof(settings_.cursorY)) ||
       !writer.value(settings_.spectrumSpanIndex) || !writeEnum(settings_.spectrumWindow) ||
       !writer.bytes(settings_.measurementEnabled.data(), sizeof(settings_.measurementEnabled)) ||
       !writeBool(settings_.zoom.active) || !writeDouble(settings_.zoom.centerFraction) ||
       !writeDouble(settings_.zoom.widthFraction) || !writer.value(settings_.zoomTimebaseIndex) ||
       !writeSize(writer, selectedChannel_) || !writeEnum(page_) || !writeBool(menuOpen_) ||
       !writer.value(section_) || !writer.value(activeTile_) ||
       !writeEnum(triggerState_) || !writer.value(autoTime_) || !writer.value(triggerElapsed_) ||
       !writeBool(!undo_.empty()) || !writeBool(!redo_.empty()) ||
       !writeBool(settings_.historyFrame.has_value())) {
        return 0;
    }
    if(settings_.historyFrame.has_value() && !writer.value(*settings_.historyFrame)) {
        return 0;
    }
    if(!writeSize(writer, traces_.size())) {
        return 0;
    }
    for(const auto& trace : traces_) {
        if(!writer.value(trace.index) || !writer.value(trace.time) ||
           !writer.bytes(trace.coupling.data(), sizeof(trace.coupling)) ||
           !writer.bytes(trace.skew.data(), sizeof(trace.skew))) {
            return 0;
        }
    }
    if(!writeSize(writer, settings_.diagramSets.size())) {
        return 0;
    }
    for(std::size_t i = 0; i < settings_.diagramSets.size(); ++i) {
        const auto& set = settings_.diagramSets[i];
        if(!writeString(writer, set.name) || !writeEnum(settings_.diagramArrangements[i]) ||
           !writeSize(writer, set.masks.size())) {
            return 0;
        }
        for(const auto mask : set.masks) {
            if(!writer.value(mask)) {
                return 0;
            }
        }
    }
    if(!writeSize(writer, settings_.activeDiagramSet) || !writeSize(writer, settings_.nextDiagramSetNumber) ||
       !writeString(writer, settings_.language) || !writer.value(settings_.brightness) ||
       !writer.value(settings_.presetSlot)) {
        return 0;
    }
    std::array<std::uint8_t, kSettingsSnapshotCapacity> snapshotBytes{};
    for(const auto& saved : savedSetups_) {
        if(!writeBool(saved.has_value())) {
            return 0;
        }
        if(saved.has_value()) {
            const std::size_t snapshotSize = encodeSettingsSnapshot(*saved, snapshotBytes.data(), snapshotBytes.size());
            if(snapshotSize == 0 || snapshotSize > std::numeric_limits<std::uint32_t>::max()) {
                return 0;
            }
            const auto wireSize = static_cast<std::uint32_t>(snapshotSize);
            if(!writer.value(wireSize) || !writer.bytes(snapshotBytes.data(), snapshotSize)) {
                return 0;
            }
        }
    }
    if(!writeEnum(settings_.acquisitionMode) ||
       !writeSize(writer, settings_.averageCount) || !writeEnum(settings_.triggerType) ||
       !writeEnum(settings_.triggerSlope) || !writeEnum(settings_.pulseCondition) ||
       !writeDouble(settings_.pulseWidthSeconds) || !writeBool(settings_.triggerNoiseReject) ||
       !writeSize(writer, settings_.measurementResults.size())) {
        return 0;
    }
    for(const auto& item : settings_.measurementResults) {
        if(!writeSize(writer, item.source) || !writeEnum(item.type) ||
           !writer.value(item.current) || !writer.value(item.mean) || !writer.value(item.minimum) ||
           !writer.value(item.maximum) || !writer.value(item.standardDeviation) ||
           !writer.value(item.count) || !writeBool(item.valid) || !writer.value(item.sumSquaredDelta)) {
            return 0;
        }
    }
    if(!writeSize(writer, settings_.measurementSource) || !writeEnum(settings_.measurementType) ||
       !writeBool(settings_.cursorTrackWaveform) || !writeSize(writer, settings_.cursorTrackChannel) ||
       !writeBool(settings_.mathEnabled) || !writeEnum(settings_.mathOperation) ||
       !writeSize(writer, settings_.mathSourceA) || !writeSize(writer, settings_.mathSourceB) ||
       !writer.value(settings_.display.intensity) || !writeEnum(settings_.display.persistence) ||
       !writer.value(settings_.display.gridIntensity) || !writeEnum(settings_.display.traceStyle) ||
       !writer.value(settings_.display.backlight) || !writeEnum(settings_.memoryDepth) ||
       !writeEnum(settings_.spectrumFftSize) || !writeEnum(settings_.spectrumAvgMode) ||
       !writer.value(settings_.triggerUpperLevel) || !writer.value(settings_.triggerLowerLevel) ||
       !writeBool(settings_.xyMode) || !writeBool(settings_.refEnabled) ||
       !writeBool(refValid_) || !writer.value(refChannel_) ||
       !writer.value(refVoltsPerDiv_) || !writer.value(refSecPerDiv_) ||
       !writeDouble(refStartTime_) || !writeDouble(refSpanSeconds_) ||
       !writeDouble(refVoltageScale_) || !writeBool(refPeakMode_) || !writeBool(refCapturedInverted_) ||
       (refValid_ && !writer.bytes(refSamples_.data(), sizeof(refSamples_))) ||
       !writeSize(writer, settings_.analysis.size())) {
        return 0;
    }
    for(const auto& item : settings_.analysis) {
        if(!writeEnum(item.kind) || !writeSize(writer, item.index)) {
            return 0;
        }
    }
    if(!writeBus(writer, settings_.bus)) return 0;
    if(!writer.value(settings_.manualSampleRateIndex)) return 0;
    if(!writer.bytes(settings_.channelTimebaseIndex.data(), sizeof(settings_.channelTimebaseIndex))) return 0;
    if(!writer.bytes(channelLabelPosX_.data(), sizeof(channelLabelPosX_))) return 0;
    if(!writer.bytes(channelLabelPosY_.data(), sizeof(channelLabelPosY_))) return 0;
    const std::uint32_t checksum = crc32(buffer, writer.size());
    std::memcpy(buffer + writer.size(), &checksum, sizeof(checksum));
    return writer.size() + sizeof(checksum);
}

bool ScopeModel::loadSettings(const std::uint8_t* buffer, std::size_t size)
{
    const bool loaded = loadSettingsData(buffer, size);
    addNotification(loaded ? NotificationSeverity::Info : NotificationSeverity::Error,
                    loaded ? "Settings loaded" : "Settings load failed");
    return loaded;
}

bool ScopeModel::loadSettingsData(const std::uint8_t* buffer, std::size_t size)
{
    if(buffer == nullptr || size < 8) {
        return false;
    }
    std::uint32_t expected = 0;
    std::memcpy(&expected, buffer + size - sizeof(expected), sizeof(expected));
    if(crc32(buffer, size - sizeof(expected)) != expected) {
        return false;
    }
    Reader reader(buffer, size - sizeof(expected));
    std::uint8_t version = 0;
    if(!reader.value(version) || version < 1U || version > kSettingsVersion) {
        return false;
    }
    Settings restored;
    const auto readBool = [&reader](bool& value) {
        std::uint8_t stored = 0;
        if(!reader.value(stored) || stored > 1U) {
            return false;
        }
        value = stored != 0U;
        return true;
    };
    const auto readEnum = [&reader](auto& value, int maximum) {
        using Enum = std::remove_reference_t<decltype(value)>;
        std::uint8_t stored = 0;
        if(!reader.value(stored) || static_cast<int>(stored) > maximum) {
            return false;
        }
        value = static_cast<Enum>(stored);
        return true;
    };

    for(auto& channel : restored.channels) {
        if(!reader.value(channel.voltsPerDivision) || !reader.value(channel.offsetDivisions) ||
           !reader.value(channel.peakToPeakVolts) || !reader.value(channel.frequencyHz) ||
           !reader.value(channel.phaseRadians) || !reader.value(channel.scaleIndex) ||
           !reader.value(channel.probeRatioIndex) || !readBool(channel.enabled) ||
           !readBool(channel.acCoupled) || !readBool(channel.terminatedAtFiftyOhms) ||
           !readBool(channel.bandwidthLimit) || !reader.value(channel.offsetVolts) ||
           !readBool(channel.invert) || !readString(reader, channel.label) ||
           !reader.value(channel.skewSeconds) || !readEnum(channel.coupling, 2) || !readEnum(channel.bandwidth, 2)) {
            return false;
        }
        channel.label = scope_model_internal::sanitizeChannelLabel(channel.label.view()).view();
    }
    if(!readEnum(restored.captureMode, 2) || !readBool(restored.running) ||
       !readSize(reader, restored.triggerSource) || !readBool(restored.triggerRising) ||
       !reader.value(restored.triggerLevel) || !reader.value(restored.triggerDelay) ||
       !reader.value(restored.triggerHoldoff) || !reader.value(restored.timebaseIndex) ||
       !reader.value(restored.horizontalPosition) || !reader.value(restored.horizontalReference) ||
       !reader.bytes(restored.cursorX.data(), sizeof(restored.cursorX)) ||
       !reader.bytes(restored.cursorY.data(), sizeof(restored.cursorY)) ||
       !reader.value(restored.spectrumSpanIndex) || !readEnum(restored.spectrumWindow, 6) ||
       !reader.bytes(restored.measurementEnabled.data(), sizeof(restored.measurementEnabled)) ||
       !readBool(restored.zoom.active) || !reader.value(restored.zoom.centerFraction) ||
       !reader.value(restored.zoom.widthFraction) || !reader.value(restored.zoomTimebaseIndex)) {
        return false;
    }
    std::size_t restoredSelectedChannel = 0;
    MenuPage restoredPage = MenuPage::Vertical;
    bool restoredMenuOpen = false;
    int restoredSection = 0;
    int restoredActiveTile = 0;
    TriggerState restoredTriggerState = TriggerState::Auto;
    double restoredAutoTime = 0.0;
    double restoredTriggerElapsed = 0.0;
    bool hadUndo = false;
    bool hadRedo = false;
    bool hasHistoryFrame = false;
    std::size_t traceCount = 0;
    if(!readSize(reader, restoredSelectedChannel) || !readEnum(restoredPage, static_cast<int>(
           version >= 5U ? MenuPage::Bus : MenuPage::Math)) ||
       !readBool(restoredMenuOpen) || !reader.value(restoredSection) || !reader.value(restoredActiveTile) ||
       !readEnum(restoredTriggerState, 3) || !reader.value(restoredAutoTime) ||
       !reader.value(restoredTriggerElapsed) || !readBool(hadUndo) || !readBool(hadRedo) ||
       !readBool(hasHistoryFrame)) {
        return false;
    }
    if(hasHistoryFrame) {
        std::uint64_t frame = 0;
        if(!reader.value(frame)) {
            return false;
        }
        restored.historyFrame = frame;
    }
    if(!readSize(reader, traceCount) || traceCount == 0 || traceCount > kHistoryCapacity) {
        return false;
    }
    StaticVector<Trace, kHistoryCapacity> restoredTraces;
    for(std::size_t i = 0; i < traceCount; ++i) {
        Trace trace{};
        if(!reader.value(trace.index) || !reader.value(trace.time) ||
           !reader.bytes(trace.coupling.data(), sizeof(trace.coupling)) ||
           !reader.bytes(trace.skew.data(), sizeof(trace.skew))) {
            return false;
        }
        restoredTraces.push_back(trace);
    }
    std::size_t diagramCount = 0;
    if(!readSize(reader, diagramCount) || diagramCount == 0 || diagramCount > kDiagramSetCapacity) {
        return false;
    }
    restored.diagramSets.clear();
    restored.diagramArrangements.clear();
    for(std::size_t i = 0; i < diagramCount; ++i) {
        DiagramSetState set;
        DiagramArrangement arrangement = DiagramArrangement::Auto;
        std::size_t maskCount = 0;
        FixedString<63> name;
        if(!readString(reader, name) || !readEnum(arrangement, 2) || !readSize(reader, maskCount) ||
           maskCount > kDiagramCapacity) {
            return false;
        }
        set.name = name.view();
        for(std::size_t mask = 0; mask < maskCount; ++mask) {
            std::uint32_t value = 0;
            if(!reader.value(value) || (value & ~((std::uint32_t{1} << kTraceCount) - 1U)) != 0U) {
                return false;
            }
            set.masks.push_back(value);
        }
        restored.diagramSets.push_back(set);
        restored.diagramArrangements.push_back(arrangement);
    }
    std::size_t measurementCount = 0;
    std::array<std::optional<Settings>, kSettingsSlotCount> restoredSavedSetups{};
    if(!readSize(reader, restored.activeDiagramSet) || !readSize(reader, restored.nextDiagramSetNumber) ||
       !readString(reader, restored.language) || !reader.value(restored.brightness) ||
       !reader.value(restored.presetSlot)) {
        return false;
    }
    for(auto& saved : restoredSavedSetups) {
        bool available = false;
        if(!readBool(available)) {
            return false;
        }
        if(available) {
            std::uint32_t snapshotSize = 0;
            std::array<std::uint8_t, kSettingsSnapshotCapacity> snapshotBytes{};
            Settings snapshot;
            if(!reader.value(snapshotSize) || snapshotSize == 0 || snapshotSize > snapshotBytes.size() ||
               !reader.bytes(snapshotBytes.data(), snapshotSize) ||
               !decodeSettingsSnapshot(snapshot, snapshotBytes.data(), snapshotSize)) {
                return false;
            }
            saved = snapshot;
        }
    }
    if(!readEnum(restored.acquisitionMode, 4) ||
       !readSize(reader, restored.averageCount) || !readEnum(restored.triggerType, 4) ||
       !readEnum(restored.triggerSlope, 2) || !readEnum(restored.pulseCondition, 2) ||
       !reader.value(restored.pulseWidthSeconds) || !readBool(restored.triggerNoiseReject) ||
       !readSize(reader, measurementCount) || measurementCount > kMeasurementCapacity) {
        return false;
    }
    for(std::size_t i = 0; i < measurementCount; ++i) {
        MeasurementResult item;
        if(!readSize(reader, item.source) || !readEnum(item.type, 11) || item.source >= kTraceCount ||
           !reader.value(item.current) || !reader.value(item.mean) || !reader.value(item.minimum) ||
           !reader.value(item.maximum) || !reader.value(item.standardDeviation) ||
           !reader.value(item.count) || !readBool(item.valid) || !reader.value(item.sumSquaredDelta)) {
            return false;
        }
        restored.measurementResults.push_back(item);
    }
    if(!readSize(reader, restored.measurementSource) || !readEnum(restored.measurementType, 11) ||
       !readBool(restored.cursorTrackWaveform) || !readSize(reader, restored.cursorTrackChannel) ||
       !readBool(restored.mathEnabled) || !readEnum(restored.mathOperation, 9) ||
       !readSize(reader, restored.mathSourceA) || !readSize(reader, restored.mathSourceB) ||
       !reader.value(restored.display.intensity) || !readEnum(restored.display.persistence, 2) ||
       !reader.value(restored.display.gridIntensity) || !readEnum(restored.display.traceStyle, 1) ||
       !reader.value(restored.display.backlight)) {
        return false;
    }
    if(version >= 2U) {
        if(!readEnum(restored.memoryDepth, 4)) {
            return false;
        }
    }
    else {
        restored.memoryDepth = MemoryDepth::Auto;
    }
    if(version >= 3U) {
        if(!readEnum(restored.spectrumFftSize, 2) || !readEnum(restored.spectrumAvgMode, 3)) {
            return false;
        }
    }
    else {
        restored.spectrumFftSize = SpectrumFftSize::Pts1024;
        restored.spectrumAvgMode = SpectrumAvgMode::Off;
    }
    bool restoredRefValid = false;
    std::uint8_t restoredRefChannel = 0;
    float restoredRefVoltsPerDiv = 0.2f;
    float restoredRefSecPerDiv = 1.0e-6f;
    double restoredRefStartTime = -5.0e-6;
    double restoredRefSpanSeconds = 10.0e-6;
    double restoredRefVoltageScale = 1.0;
    bool restoredRefPeakMode = false;
    bool restoredRefCapturedInverted = false;
    std::array<std::int16_t, kRefSampleCount> restoredRefSamples{};
    if(version >= 5U) {
        if(!reader.value(restored.triggerUpperLevel) || !reader.value(restored.triggerLowerLevel) ||
           !readBool(restored.xyMode) || !readBool(restored.refEnabled) ||
           !readBool(restoredRefValid) || !reader.value(restoredRefChannel) ||
           !reader.value(restoredRefVoltsPerDiv) || !reader.value(restoredRefSecPerDiv) ||
           !reader.value(restoredRefStartTime) || !reader.value(restoredRefSpanSeconds) ||
           !reader.value(restoredRefVoltageScale) || !readBool(restoredRefPeakMode) ||
           !readBool(restoredRefCapturedInverted) ||
           !std::isfinite(restored.triggerUpperLevel) || !std::isfinite(restored.triggerLowerLevel) ||
           restored.triggerLowerLevel > restored.triggerUpperLevel ||
           restoredRefChannel >= kTraceCount ||
           !std::isfinite(restoredRefVoltsPerDiv) || restoredRefVoltsPerDiv <= 0.0f ||
           !std::isfinite(restoredRefSecPerDiv) || restoredRefSecPerDiv <= 0.0f ||
           !std::isfinite(restoredRefStartTime) || std::fabs(restoredRefStartTime) > 1.0e6 ||
           !std::isfinite(restoredRefSpanSeconds) || restoredRefSpanSeconds <= 0.0 || restoredRefSpanSeconds > 1.0e6 ||
           !std::isfinite(restoredRefVoltageScale) || restoredRefVoltageScale <= 0.0 || restoredRefVoltageScale > 1.0e9) {
            return false;
        }
        if(restoredRefValid) {
            if(!reader.bytes(restoredRefSamples.data(), sizeof(restoredRefSamples))) {
                return false;
            }
        }
    }
    else if(version == 4U) {
        std::array<std::int16_t, kRefLegacySampleCount> legacySamples{};
        if(!reader.value(restored.triggerUpperLevel) || !reader.value(restored.triggerLowerLevel) ||
           !readBool(restored.xyMode) || !readBool(restored.refEnabled) ||
           !readBool(restoredRefValid) || !reader.value(restoredRefChannel) ||
           !reader.value(restoredRefVoltsPerDiv) || !reader.value(restoredRefSecPerDiv) ||
           !std::isfinite(restored.triggerUpperLevel) || !std::isfinite(restored.triggerLowerLevel) ||
           restored.triggerLowerLevel > restored.triggerUpperLevel ||
           restoredRefChannel >= kChannelCount ||
           !std::isfinite(restoredRefVoltsPerDiv) || restoredRefVoltsPerDiv <= 0.0f ||
           !std::isfinite(restoredRefSecPerDiv) || restoredRefSecPerDiv <= 0.0f) {
            return false;
        }
        if(restoredRefValid) {
            if(!reader.bytes(legacySamples.data(), sizeof(legacySamples))) {
                return false;
            }
            for(const std::int16_t code : legacySamples) {
                if(code < -12288 || code > 12288) {
                    return false;
                }
            }
            constexpr std::array<double, 4> kProbeScales{1.0, 10.0, 100.0, 1000.0};
            const auto& refChState = restored.channels[restoredRefChannel];
            const double probe = kProbeScales[static_cast<std::size_t>(std::clamp(refChState.probeRatioIndex, 0, 3))];
            const double effVdiv = static_cast<double>(restoredRefVoltsPerDiv) * probe;
            const double sign = refChState.invert ? -1.0 : 1.0;
            const double span = 10.0 * static_cast<double>(restoredRefSecPerDiv);
            const double startT = (-5.0 + restored.horizontalPosition) * static_cast<double>(restoredRefSecPerDiv) +
                                  restored.triggerDelay;
            if(!std::isfinite(effVdiv) || effVdiv <= 0.0 || effVdiv > 1.0e9 ||
               !std::isfinite(span) || span <= 0.0 || span > 1.0e6 ||
               !std::isfinite(startT) || std::fabs(startT) > 1.0e6) {
                return false;
            }
            restoredRefStartTime = startT;
            restoredRefSpanSeconds = span;
            restoredRefPeakMode = false;
            restoredRefCapturedInverted = refChState.invert;
            restoredRefVoltsPerDiv = static_cast<float>(effVdiv);
            std::array<double, kRefSampleCount> migratedVolts{};
            double maxAbsV = 0.0;
            for(std::size_t i = 0; i < kRefSampleCount; ++i) {
                const double pos = (static_cast<double>(i) / static_cast<double>(kRefSampleCount - 1U)) *
                                   static_cast<double>(kRefLegacySampleCount - 1U);
                const std::size_t i0 = static_cast<std::size_t>(pos);
                const std::size_t i1 = std::min(i0 + 1U, kRefLegacySampleCount - 1U);
                const double f = pos - static_cast<double>(i0);
                const double d = (static_cast<double>(legacySamples[i0]) * (1.0 - f) +
                                  static_cast<double>(legacySamples[i1]) * f) / 2048.0;
                const double v = ((d - refChState.offsetDivisions) * sign) * effVdiv - refChState.offsetVolts * probe;
                migratedVolts[i] = v;
                if(std::isfinite(v)) maxAbsV = std::max(maxAbsV, std::fabs(v));
            }
            const double scaleV = std::clamp(maxAbsV, 1.0e-6, 1.0e9);
            restoredRefVoltageScale = scaleV;
            for(std::size_t i = 0; i < kRefSampleCount; ++i) {
                const double v = std::isfinite(migratedVolts[i]) ? migratedVolts[i] : 0.0;
                restoredRefSamples[i] = static_cast<std::int16_t>(
                    std::lround(std::clamp((v / scaleV) * 32767.0, -32767.0, 32767.0)));
            }
        }
    }
    else {
        restored.triggerUpperLevel = 0.25f;
        restored.triggerLowerLevel = -0.25f;
        restored.xyMode = false;
        restored.refEnabled = false;
    }
    std::size_t analysisCount = 0;
    if(!readSize(reader, analysisCount) || analysisCount > kAnalysisCapacity) {
        return false;
    }
    restored.analysis.clear();
    for(std::size_t i = 0; i < analysisCount; ++i) {
        AnalysisObject item{};
        if(!readEnum(item.kind, static_cast<int>(AnalysisKind::ConfiguredMeasurement)) || !readSize(reader, item.index)) {
            return false;
        }
        restored.analysis.push_back(item);
    }
    if(version >= 5U && reader.position() < size - sizeof(expected) && !readBus(reader, restored.bus)) return false;
    if(version >= 6U && reader.position() < size - sizeof(expected)) {
        if(!reader.value(restored.manualSampleRateIndex) || restored.manualSampleRateIndex >= 12U) {
            return false;
        }
    }
    else {
        restored.manualSampleRateIndex = 0U;
    }
    std::array<std::uint16_t, kChannelCount> restoredLabelPosX{{180U, 180U, 180U, 180U}};
    std::array<std::uint16_t, kChannelCount> restoredLabelPosY{{120U, 240U, 360U, 480U}};
    if(version >= 7U && reader.position() < size - sizeof(expected)) {
        if(!reader.bytes(restored.channelTimebaseIndex.data(), sizeof(restored.channelTimebaseIndex)) ||
           !reader.bytes(restoredLabelPosX.data(), sizeof(restoredLabelPosX)) ||
           !reader.bytes(restoredLabelPosY.data(), sizeof(restoredLabelPosY))) {
            return false;
        }
        for(const std::int8_t idx : restored.channelTimebaseIndex) {
            if(idx < 0 || static_cast<std::size_t>(idx) >= kSerializedTimebases.size()) {
                return false;
            }
        }
        for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
            restoredLabelPosX[ch] = std::clamp<std::uint16_t>(restoredLabelPosX[ch], 60U, 940U);
            restoredLabelPosY[ch] = std::clamp<std::uint16_t>(restoredLabelPosY[ch], 60U, 900U);
        }
    }
    else {
        restored.channelTimebaseIndex.fill(static_cast<std::int8_t>(std::clamp(
            restored.timebaseIndex, 0, static_cast<int>(kSerializedTimebases.size()) - 1)));
    }
    if(reader.position() != size - sizeof(expected)) {
        return false;
    }
    if(restored.zoom.widthFraction <= 0.0 || restored.zoom.widthFraction > 1.0 ||
       restored.zoom.centerFraction < 0.0 || restored.zoom.centerFraction > 1.0 ||
       restored.activeDiagramSet >= restored.diagramSets.size() ||
       restored.triggerSource >= kChannelCount || restored.measurementSource >= kTraceCount ||
       restored.cursorTrackChannel >= kTraceCount || restored.mathSourceA >= kChannelCount ||
       restored.mathSourceB >= kChannelCount || (restored.measurementSource == kChannelCount && !restored.mathEnabled) ||
       restored.timebaseIndex < 0 ||
       static_cast<std::size_t>(restored.timebaseIndex) >= kSerializedTimebases.size() ||
       restored.zoomTimebaseIndex < 0 || static_cast<std::size_t>(restored.zoomTimebaseIndex) >= kSerializedTimebases.size() ||
       restored.averageCount < 2 || restored.averageCount > 64 || restored.brightness < 0 || restored.brightness > 100 ||
       restored.display.intensity < 0 || restored.display.intensity > 100 ||
       restored.display.gridIntensity < 0 || restored.display.gridIntensity > 100 ||
       restored.display.backlight < 0 || restored.display.backlight > 100) {
        return false;
    }
    if(restoredSelectedChannel >= kChannelCount || restoredSection < 0 || restoredSection >= 5 ||
       restoredActiveTile < 0 || restoredTraces.empty() ||
       !std::isfinite(restoredAutoTime) || !std::isfinite(restoredTriggerElapsed) ||
       (restored.historyFrame.has_value() &&
        (*restored.historyFrame < restoredTraces.front().index || *restored.historyFrame > restoredTraces.back().index)) ||
       static_cast<std::size_t>(restored.presetSlot) >= kSettingsSlotCount || restored.presetSlot < 0 ||
       restored.horizontalReference < 0 || restored.horizontalReference > 2 ||
       restored.spectrumSpanIndex < 0 || static_cast<std::size_t>(restored.spectrumSpanIndex) >= 10U) {
        return false;
    }
    for(const auto& channel : restored.channels) {
        if(channel.scaleIndex < 0 || channel.scaleIndex >= 9 || channel.probeRatioIndex < 0 ||
           channel.probeRatioIndex >= 4 || !std::isfinite(channel.voltsPerDivision) ||
           channel.voltsPerDivision <= 0.0 || !std::isfinite(channel.offsetDivisions) ||
           !std::isfinite(channel.peakToPeakVolts) || !std::isfinite(channel.frequencyHz) ||
           channel.frequencyHz <= 0.0 || !std::isfinite(channel.phaseRadians) ||
           !std::isfinite(channel.offsetVolts) || !std::isfinite(channel.skewSeconds)) {
            return false;
        }
    }
    for(std::size_t i = 0; i < restoredTraces.size(); ++i) {
        const auto& trace = restoredTraces[i];
        if(trace.index == 0 || !std::isfinite(trace.time) ||
           (i > 0 && trace.index != restoredTraces[i - 1].index + 1)) {
            return false;
        }
        for(const auto coupling : trace.coupling) {
            if(static_cast<int>(coupling) < 0 || static_cast<int>(coupling) > 2) {
                return false;
            }
        }
    }
    restored.zoom.secondsPerDivision = restored.zoom.widthFraction *
        kSerializedTimebases[static_cast<std::size_t>(restored.timebaseIndex)];
    auto previous = settings_;
    settings_ = restored;
    channelLabelPosX_ = restoredLabelPosX;
    channelLabelPosY_ = restoredLabelPosY;
    resetBus();
    refValid_ = restoredRefValid;
    refChannel_ = restoredRefChannel;
    const bool allowMathRef = settings_.mathEnabled && settings_.mathOperation != MathOperation::Fft;
    refSource_ = (restoredRefChannel == kChannelCount && !allowMathRef) ? 0U : restoredRefChannel;
    refVoltsPerDiv_ = restoredRefVoltsPerDiv;
    refSecPerDiv_ = restoredRefSecPerDiv;
    refStartTime_ = restoredRefStartTime;
    refSpanSeconds_ = restoredRefSpanSeconds;
    refVoltageScale_ = restoredRefVoltageScale;
    refPeakMode_ = restoredRefPeakMode;
    refCapturedInverted_ = restoredRefCapturedInverted;
    refSamples_ = restoredRefSamples;
    ++refGeneration_;
    savedSetups_ = restoredSavedSetups;
    selectedChannel_ = restoredSelectedChannel;
    page_ = restoredPage;
    menuOpen_ = restoredMenuOpen;
    section_ = restoredSection;
    activeTile_ = restoredActiveTile;
    traces_ = restoredTraces;
    nextTraceIndex_ = traces_.back().index + 1;
    autoTime_ = restoredAutoTime;
    triggerElapsed_ = restoredTriggerElapsed;
    triggerState_ = restoredTriggerState;
    undo_.clear();
    redo_.clear();
    const bool settingsChanged = !(previous == settings_);
    if(settingsChanged || hadUndo) {
        undo_.push_back(previous);
    }
    if(hadRedo) {
        redo_.push_back(previous);
    }
    ++waveformRevision_;
    markRevisionChanged();
    return true;
}

bool ScopeModel::exportCsv(double startSeconds, double stepSeconds, std::size_t samples,
                           CsvSink sink, void* context) const
{
    if(sink == nullptr || !std::isfinite(startSeconds) || !std::isfinite(stepSeconds) || stepSeconds <= 0.0) {
        return false;
    }
    FixedString<128> header = "Time (s)";
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        header.append(",CH");
        FixedString<16> index;
        index.format("%u", static_cast<unsigned>(ch + 1));
        header.append(index.view());
        header.append(" (V)");
    }
    if(mathEnabled()) {
        header.append(",M1 (V)");
    }
    header.append("\n");
    if(!sink(context, header.view())) {
        return false;
    }
    for(std::size_t sample = 0; sample < samples; ++sample) {
        const double timeValue = startSeconds + static_cast<double>(sample) * stepSeconds;
        FixedString<256> row;
        row.format("%.12g", timeValue);
        for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
            FixedString<40> value;
            value.format(",%.12g", sampleVoltage(ch, timeValue));
            row.append(value.view());
        }
        if(mathEnabled()) {
            FixedString<40> value;
            value.format(",%.12g", sampleVoltage(kChannelCount, timeValue));
            row.append(value.view());
        }
        row.append("\n");
        if(!sink(context, row.view())) {
            return false;
        }
    }
    return true;
}

} // namespace freescope
