#pragma once

#include "scope_model.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace freescope::pc_host {

constexpr std::uint32_t kWaveMagic = 0x46535746U; /* Little-endian wire bytes: 46 57 53 46 */
constexpr std::uint16_t kWaveV1Version = 1U;
constexpr std::uint16_t kWaveV1HeaderBytes = 32U;
constexpr std::uint16_t kWaveV2Version = 2U;
constexpr std::uint16_t kWaveV2HeaderBytes = 96U;
constexpr std::uint16_t kWaveV3Version = 3U;
constexpr std::uint16_t kWaveV3MaxHeaderBytes = 512U;
constexpr std::uint16_t kWaveFlagTriggered = 0x0001U;
constexpr std::uint16_t kWaveFlagClipping = 0x0002U;
constexpr std::uint16_t kWaveFlagCrcValid = 0x0004U;
constexpr std::uint16_t kWaveFlagHeaderCrc = 0x0008U;

enum WaveTlvTag : std::uint16_t {
    kWaveTlvChSampleRateHz   = 0x0001U,
    kWaveTlvChVoltsPerCodeNv = 0x0002U,
    kWaveTlvChOffsetUv       = 0x0003U,
    kWaveTlvTriggerOffsetPs  = 0x0004U,
    kWaveTlvAcqSubMode       = 0x0005U,
    kWaveTlvHeaderCrc32      = 0x00FFU,
};

constexpr std::size_t kMaxWaveChannels = 4U;
constexpr std::size_t kMaxWaveDepth = 16384U;
constexpr std::size_t kMaxWaveFrameBytes =
    kWaveV3MaxHeaderBytes + kMaxWaveChannels * kMaxWaveDepth * sizeof(std::int16_t);

struct WaveHeader {
    std::uint32_t magic = 0;
    std::uint16_t version = 0;
    std::uint16_t headerBytes = 0;
    std::uint32_t seq = 0;
    std::uint32_t timestampUs = 0;
    std::uint8_t channelMask = 0;
    std::uint8_t sampleFormat = 0; /* 0 = int8, 1 = int16 Q8.8 */
    std::uint16_t flags = 0;
    std::uint32_t pointCount = 0;
    std::uint32_t payloadBytes = 0;
    std::uint32_t payloadCrc32 = 0;
};

struct WaveMetaV2 {
    std::uint64_t sampleRateHz = 0;
    std::int64_t triggerOffsetPs = 0;
    std::uint32_t timebaseNsDiv = 0;
    std::int32_t trigLevelUv = 0;
    std::uint8_t acqMode = 1; /* 0=STOP, 1=RUN, 2=SINGLE */
    std::uint8_t trigSource = 0;
    std::uint8_t trigEdge = 0; /* 0=RISE, 1=FALL */
    std::uint8_t reserved = 0;
    std::array<std::uint32_t, kMaxWaveChannels> voltsPerDivUv{};
    std::array<std::int32_t, kMaxWaveChannels> offsetUv{};
    std::array<std::uint8_t, kMaxWaveChannels> chCoupling{};
};

struct WaveMetaV3Tlv {
    bool hasChSampleRate = false;
    std::array<std::uint64_t, kMaxWaveChannels> chSampleRateHz{};
    bool hasChVoltsPerCode = false;
    std::array<std::uint64_t, kMaxWaveChannels> chVoltsPerCodeNv{};
    bool hasChOffsetUv = false;
    std::array<std::int32_t, kMaxWaveChannels> chOffsetUv{};
    bool hasTriggerOffsetPs = false;
    std::int64_t triggerOffsetPs = 0;
    bool hasAcqSubMode = false;
    std::uint8_t acqSubMode = 0; /* 0=Normal, 1=PeakDetect, 2=HighRes, 3=Average, 4=Roll */
    std::uint8_t avgCount = 1;
    bool headerCrcChecked = false;
    bool headerCrcValid = true;
};

struct DecodedWaveFrame {
    WaveHeader header{};
    bool hasMetaV2 = false;
    WaveMetaV2 meta{};
    bool hasMetaV3 = false;
    WaveMetaV3Tlv metaV3{};
    bool crcChecked = false;
    bool crcValid = true;
    std::uint64_t receiveTimestampNs = 0;
    std::uint64_t connectionEpoch = 0;
    double adcSampleRateHz = 250.0e6;
    double effectiveSampleRateHz = 100.0e6;
    double triggerTimeSeconds = 0.0;
    std::size_t pointsPerChannel = 0;
    std::array<bool, kMaxWaveChannels> channelPresent{};
    std::array<double, kMaxWaveChannels> voltsPerCode{};
    std::array<double, kMaxWaveChannels> offsetVolts{};
    std::array<MeasurementValues, kMaxWaveChannels> measurements{};
    std::array<std::array<std::int16_t, kMaxWaveDepth>, kMaxWaveChannels> samplesQ88{};
};

struct RemoteChannelState {
    bool enabled = false;
    std::uint32_t voltsPerDivMv = 200;
    std::int32_t offsetMv = 0;
    std::uint8_t coupling = 0; /* 0=DC, 1=AC, 2=GND */
    bool invert = false;
    std::uint16_t probeRatio = 1;
};

struct RemoteRefData {
    static constexpr std::size_t kSampleCount = 128;
    bool valid = false;
    std::uint8_t channel = 0;
    bool peakMode = false;
    bool inverted = false;
    std::uint32_t refGeneration = 0;
    double voltageScale = 1.0;
    double startTime = -5.0e-6;
    double spanSeconds = 10.0e-6;
    float voltsPerDiv = 0.2f;
    float secPerDiv = 1.0e-6f;
    std::array<std::int16_t, kSampleCount> samples{};
};

struct RemoteScopeState {
    bool valid = false;
    std::uint8_t acqMode = 1; /* 0=STOP, 1=RUN, 2=SINGLE */
    std::uint64_t sampleRateHz = 100000000ULL;
    std::uint32_t depthPoints = 1024;
    std::uint32_t timebaseNsDiv = 1000;
    std::uint8_t channelMask = 0x0F;
    std::uint8_t trigSource = 0; /* 0..3 */
    std::int32_t trigLevelMv = 0;
    bool trigRising = true;
    std::uint8_t trigEdge = 0; /* 0=RISE, 1=FALL, 2=BOTH */
    bool crcEnabled = true;
    bool hasExtended = false;
    std::int32_t hposMilliDivs = 0;
    std::uint8_t memoryDepth = 0;
    bool hasManualSampleRate = false;
    std::uint8_t manualSampleRateIndex = 0;
    bool hasSpecPoints = false;
    bool hasSpecWin = false;
    bool hasSpecAvg = false;
    bool hasSpecSpan = false;
    std::uint8_t spectrumFftSize = 0;
    std::uint8_t spectrumWindow = 0;
    std::uint8_t spectrumAvgMode = 0;
    std::uint8_t spectrumSpanIndex = 3;
    std::uint8_t acqType = 0;
    std::uint8_t trigType = 0;
    std::uint8_t persistence = 0;
    std::uint8_t traceStyle = 0;
    std::int32_t intensity = 100;
    bool xyMode = false;
    bool refValid = false;
    bool refEnabled = false;
    std::uint8_t refChannel = 0;
    std::uint8_t refSource = 0;
    std::uint32_t refGen = 0;
    bool mathEnabled = false;
    std::uint8_t mathOp = 0;
    bool chinese = false;
    bool hasMeas = false;
    std::array<MeasurementValues, kMaxWaveChannels> meas{};
    bool hasChannelTimebases = false;
    std::array<std::int8_t, kMaxWaveChannels> channelTimebaseIndex{{3, 3, 3, 3}};
    bool hasLabels = false;
    std::array<FixedString<48>, kMaxWaveChannels> labels{};
    std::array<std::uint16_t, kMaxWaveChannels> labelPosX{{180, 180, 180, 180}};
    std::array<std::uint16_t, kMaxWaveChannels> labelPosY{{120, 120, 120, 120}};
    RemoteRefData refData{};
    std::array<RemoteChannelState, kMaxWaveChannels> channels{};
};

std::uint32_t ieeeCrc32(const std::uint8_t* data, std::size_t len);
std::size_t countActiveChannels(std::uint8_t channelMask);

bool parseWaveHeader(const std::uint8_t* bytes, std::size_t len, WaveHeader& hdr,
                     WaveMetaV2& meta, bool& hasMetaV2);
bool parseWaveHeaderV3(const std::uint8_t* bytes, std::size_t len, WaveHeader& hdr,
                       WaveMetaV2& meta, bool& hasMetaV2,
                       WaveMetaV3Tlv& tlv, bool& hasMetaV3);

std::size_t packWaveHeaderV1(const WaveHeader& hdr, std::uint8_t* out, std::size_t cap);
std::size_t packWaveHeaderV2(const WaveHeader& hdr, const WaveMetaV2& meta,
                             std::uint8_t* out, std::size_t cap);
std::size_t packWaveHeaderV3(const WaveHeader& hdr, const WaveMetaV2& meta,
                             const WaveMetaV3Tlv& tlv, bool includeHeaderCrc,
                             std::uint8_t* out, std::size_t cap);

bool decodeWaveFrame(const std::uint8_t* frameBytes, std::size_t frameLen,
                     const std::array<double, kMaxWaveChannels>& fallbackVoltsPerDiv,
                     double fallbackTimebaseSecPerDiv, double fallbackSampleRateHz,
                     DecodedWaveFrame& out);

bool parseStateJson(std::string_view text, RemoteScopeState& out);
bool parseRefLine(std::string_view text, RemoteRefData& out);

} // namespace freescope::pc_host
