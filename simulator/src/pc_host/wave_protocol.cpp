#include "pc_host/wave_protocol.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace freescope::pc_host {
namespace {

std::uint16_t getLe16(const std::uint8_t* p)
{
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(p[0]) | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t getLe32(const std::uint8_t* p)
{
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t getLe64(const std::uint8_t* p)
{
    return static_cast<std::uint64_t>(getLe32(p)) |
           (static_cast<std::uint64_t>(getLe32(p + 4)) << 32);
}

void putLe16(std::uint8_t* p, std::uint16_t v)
{
    p[0] = static_cast<std::uint8_t>(v & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFU);
}

void putLe32(std::uint8_t* p, std::uint32_t v)
{
    p[0] = static_cast<std::uint8_t>(v & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFU);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFU);
}

void putLe64(std::uint8_t* p, std::uint64_t v)
{
    putLe32(p, static_cast<std::uint32_t>(v & 0xFFFFFFFFULL));
    putLe32(p + 4, static_cast<std::uint32_t>(v >> 32));
}

MeasurementValues computeChannelMeasurements(const std::int16_t* samplesQ88, std::size_t count,
                                             double voltsPerCode, double offsetVolts,
                                             double sampleRateHz)
{
    MeasurementValues m{0.0, 0.0, 0.0, 0.0};
    if(samplesQ88 == nullptr || count == 0) {
        return m;
    }
    const double scale = voltsPerCode / 256.0;
    double minV = 1e30;
    double maxV = -1e30;
    double sum = 0.0;
    double sumSq = 0.0;
    for(std::size_t i = 0; i < count; ++i) {
        const double v = static_cast<double>(samplesQ88[i]) * scale + offsetVolts;
        if(v < minV) minV = v;
        if(v > maxV) maxV = v;
        sum += v;
        sumSq += v * v;
    }
    const double mean = sum / static_cast<double>(count);
    const double vpp = maxV - minV;
    m.meanVolts = mean;
    m.peakToPeakVolts = vpp;
    m.rmsVolts = std::sqrt(sumSq / static_cast<double>(count));

    /* Estimate fundamental frequency via rising hysteresis mid-level crossings. */
    if(vpp > 1e-6 && count >= 4 && sampleRateHz > 0.0) {
        const double mid = 0.5 * (minV + maxV);
        const double hyst = 0.1 * vpp;
        bool armedLow = false;
        double firstCross = -1.0;
        double lastCross = -1.0;
        std::size_t crossings = 0;
        double prevV = static_cast<double>(samplesQ88[0]) * scale + offsetVolts;
        if(prevV < mid - hyst) armedLow = true;
        for(std::size_t i = 1; i < count; ++i) {
            const double v = static_cast<double>(samplesQ88[i]) * scale + offsetVolts;
            if(v < mid - hyst) {
                armedLow = true;
            }
            else if(armedLow && prevV < mid && v >= mid) {
                const double frac = (v > prevV) ? (mid - prevV) / (v - prevV) : 0.0;
                const double pos = static_cast<double>(i - 1) + std::clamp(frac, 0.0, 1.0);
                if(crossings == 0) firstCross = pos;
                lastCross = pos;
                ++crossings;
                armedLow = false;
            }
            prevV = v;
        }
        if(crossings >= 2 && lastCross > firstCross) {
            const double periodSamples = (lastCross - firstCross) / static_cast<double>(crossings - 1);
            if(periodSamples > 0.0) {
                m.frequencyHz = sampleRateHz / periodSamples;
            }
        }
    }
    return m;
}

bool extractJsonInt(std::string_view text, std::string_view key, std::int64_t& value)
{
    const auto pos = text.find(key);
    if(pos == std::string_view::npos) return false;
    std::size_t i = pos + key.size();
    while(i < text.size() && (text[i] == ' ' || text[i] == ':')) ++i;
    if(i >= text.size()) return false;
    char buf[32]{};
    std::size_t n = 0;
    if(text[i] == '-' || text[i] == '+') buf[n++] = text[i++];
    while(i < text.size() && text[i] >= '0' && text[i] <= '9' && n + 1 < sizeof(buf)) {
        buf[n++] = text[i++];
    }
    if(n == 0 || (n == 1 && (buf[0] == '-' || buf[0] == '+'))) return false;
    char* end = nullptr;
    value = std::strtoll(buf, &end, 10);
    return end != buf && *end == '\0';
}

bool extractJsonBoolOrInt(std::string_view text, std::string_view key, bool& value)
{
    const auto pos = text.find(key);
    if(pos == std::string_view::npos) return false;
    std::size_t i = pos + key.size();
    while(i < text.size() && (text[i] == ' ' || text[i] == ':')) ++i;
    if(i >= text.size()) return false;
    if(text.substr(i, 4) == "true") {
        value = true;
        return true;
    }
    if(text.substr(i, 5) == "false") {
        value = false;
        return true;
    }
    std::int64_t num = 0;
    if(extractJsonInt(text, key, num)) {
        value = (num != 0);
        return true;
    }
    return false;
}

bool extractJsonString(std::string_view text, std::string_view key, std::string_view& value)
{
    const auto pos = text.find(key);
    if(pos == std::string_view::npos) return false;
    std::size_t i = pos + key.size();
    while(i < text.size() && (text[i] == ' ' || text[i] == ':')) ++i;
    if(i >= text.size() || text[i] != '"') return false;
    ++i;
    const std::size_t start = i;
    while(i < text.size() && text[i] != '"') ++i;
    if(i >= text.size()) return false;
    value = text.substr(start, i - start);
    return true;
}

} // namespace

std::uint32_t ieeeCrc32(const std::uint8_t* data, std::size_t len)
{
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for(std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for(int b = 0; b < 8; ++b) {
                c = (c & 1U) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = 0xFFFFFFFFU;
    for(std::size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFU;
}

std::size_t countActiveChannels(std::uint8_t channelMask)
{
    std::size_t count = 0;
    for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
        if((channelMask & (1U << ch)) != 0U) {
            ++count;
        }
    }
    return count;
}

std::size_t packWaveHeaderV1(const WaveHeader& hdr, std::uint8_t* out, std::size_t cap)
{
    if(out == nullptr || cap < kWaveV1HeaderBytes) return 0;
    putLe32(out + 0, hdr.magic);
    putLe16(out + 4, hdr.version);
    putLe16(out + 6, hdr.headerBytes);
    putLe32(out + 8, hdr.seq);
    putLe32(out + 12, hdr.timestampUs);
    out[16] = hdr.channelMask;
    out[17] = hdr.sampleFormat;
    putLe16(out + 18, hdr.flags);
    putLe32(out + 20, hdr.pointCount);
    putLe32(out + 24, hdr.payloadBytes);
    putLe32(out + 28, hdr.payloadCrc32);
    return kWaveV1HeaderBytes;
}

std::size_t packWaveHeaderV2(const WaveHeader& hdr, const WaveMetaV2& meta,
                             std::uint8_t* out, std::size_t cap)
{
    if(out == nullptr || cap < kWaveV2HeaderBytes) return 0;
    WaveHeader v2 = hdr;
    v2.magic = kWaveMagic;
    v2.version = kWaveV2Version;
    v2.headerBytes = kWaveV2HeaderBytes;
    if(packWaveHeaderV1(v2, out, cap) != kWaveV1HeaderBytes) return 0;

    std::size_t p = kWaveV1HeaderBytes;
    putLe64(out + p, meta.sampleRateHz); p += 8;
    putLe64(out + p, static_cast<std::uint64_t>(meta.triggerOffsetPs)); p += 8;
    putLe32(out + p, meta.timebaseNsDiv); p += 4;
    putLe32(out + p, static_cast<std::uint32_t>(meta.trigLevelUv)); p += 4;
    out[p++] = meta.acqMode;
    out[p++] = meta.trigSource;
    out[p++] = meta.trigEdge;
    out[p++] = meta.reserved;
    for(std::size_t i = 0; i < kMaxWaveChannels; ++i, p += 4) {
        putLe32(out + p, meta.voltsPerDivUv[i]);
    }
    for(std::size_t i = 0; i < kMaxWaveChannels; ++i, p += 4) {
        putLe32(out + p, static_cast<std::uint32_t>(meta.offsetUv[i]));
    }
    for(std::size_t i = 0; i < kMaxWaveChannels; ++i) {
        out[p++] = meta.chCoupling[i];
    }
    return p;
}

std::size_t packWaveHeaderV3(const WaveHeader& hdr, const WaveMetaV2& meta,
                             const WaveMetaV3Tlv& tlv, bool includeHeaderCrc,
                             std::uint8_t* out, std::size_t cap)
{
    if(out == nullptr || cap < kWaveV2HeaderBytes) return 0;
    const std::size_t base = packWaveHeaderV2(hdr, meta, out, cap);
    if(base != kWaveV2HeaderBytes) return 0;

    std::size_t p = kWaveV2HeaderBytes;
    auto writeTlvHdr = [&](std::uint16_t tag, std::uint16_t valLen) -> bool {
        const std::size_t aligned = (static_cast<std::size_t>(valLen) + 3U) & ~std::size_t(3U);
        if(p + 4U + aligned > cap || p + 4U + aligned > kWaveV3MaxHeaderBytes) return false;
        putLe16(out + p, tag);
        putLe16(out + p + 2U, valLen);
        p += 4U;
        return true;
    };
    auto padTo4 = [&](std::uint16_t valLen) {
        const std::size_t rem = static_cast<std::size_t>(valLen) & 3U;
        if(rem != 0U) {
            for(std::size_t k = 0; k < 4U - rem; ++k) out[p++] = 0U;
        }
    };

    if(tlv.hasChSampleRate) {
        if(!writeTlvHdr(kWaveTlvChSampleRateHz, 32U)) return 0;
        for(std::size_t i = 0; i < kMaxWaveChannels; ++i, p += 8U) {
            putLe64(out + p, tlv.chSampleRateHz[i]);
        }
    }
    if(tlv.hasChVoltsPerCode) {
        if(!writeTlvHdr(kWaveTlvChVoltsPerCodeNv, 32U)) return 0;
        for(std::size_t i = 0; i < kMaxWaveChannels; ++i, p += 8U) {
            putLe64(out + p, tlv.chVoltsPerCodeNv[i]);
        }
    }
    if(tlv.hasChOffsetUv) {
        if(!writeTlvHdr(kWaveTlvChOffsetUv, 16U)) return 0;
        for(std::size_t i = 0; i < kMaxWaveChannels; ++i, p += 4U) {
            putLe32(out + p, static_cast<std::uint32_t>(tlv.chOffsetUv[i]));
        }
    }
    if(tlv.hasTriggerOffsetPs) {
        if(!writeTlvHdr(kWaveTlvTriggerOffsetPs, 8U)) return 0;
        putLe64(out + p, static_cast<std::uint64_t>(tlv.triggerOffsetPs));
        p += 8U;
    }
    if(tlv.hasAcqSubMode) {
        if(!writeTlvHdr(kWaveTlvAcqSubMode, 4U)) return 0;
        out[p++] = tlv.acqSubMode;
        out[p++] = tlv.avgCount;
        out[p++] = 0U;
        out[p++] = 0U;
        padTo4(4U);
    }

    const std::size_t finalHeaderBytes = p + (includeHeaderCrc ? 8U : 0U);
    if(finalHeaderBytes > cap || finalHeaderBytes > kWaveV3MaxHeaderBytes) return 0;

    /* Finalize version=3, headerBytes, and optional kWaveFlagHeaderCrc before computing header CRC */
    putLe16(out + 4U, kWaveV3Version);
    putLe16(out + 6U, static_cast<std::uint16_t>(finalHeaderBytes));
    const std::uint16_t finalFlags = includeHeaderCrc
                                         ? static_cast<std::uint16_t>(hdr.flags | kWaveFlagHeaderCrc)
                                         : hdr.flags;
    putLe16(out + 18U, finalFlags);

    if(includeHeaderCrc) {
        const std::uint32_t hcrc = ieeeCrc32(out, p);
        putLe16(out + p, kWaveTlvHeaderCrc32);
        putLe16(out + p + 2U, 4U);
        putLe32(out + p + 4U, hcrc);
        p += 8U;
    }
    return p;
}

bool parseWaveHeaderV3(const std::uint8_t* bytes, std::size_t len, WaveHeader& hdr,
                       WaveMetaV2& meta, bool& hasMetaV2,
                       WaveMetaV3Tlv& tlv, bool& hasMetaV3)
{
    hasMetaV2 = false;
    hasMetaV3 = false;
    meta = {};
    tlv = {};
    if(bytes == nullptr || len < kWaveV1HeaderBytes) return false;
    hdr.magic = getLe32(bytes + 0);
    hdr.version = getLe16(bytes + 4);
    hdr.headerBytes = getLe16(bytes + 6);
    hdr.seq = getLe32(bytes + 8);
    hdr.timestampUs = getLe32(bytes + 12);
    hdr.channelMask = bytes[16];
    hdr.sampleFormat = bytes[17];
    hdr.flags = getLe16(bytes + 18);
    hdr.pointCount = getLe32(bytes + 20);
    hdr.payloadBytes = getLe32(bytes + 24);
    hdr.payloadCrc32 = getLe32(bytes + 28);

    if(hdr.magic != kWaveMagic) return false;
    if(hdr.version == kWaveV1Version) {
        return hdr.headerBytes == kWaveV1HeaderBytes;
    }
    if(hdr.version == kWaveV2Version || hdr.version == kWaveV3Version) {
        if(hdr.version == kWaveV2Version && hdr.headerBytes != kWaveV2HeaderBytes) return false;
        if(hdr.version == kWaveV3Version &&
           (hdr.headerBytes < kWaveV2HeaderBytes || hdr.headerBytes > kWaveV3MaxHeaderBytes ||
            (hdr.headerBytes & 3U) != 0U)) {
            return false;
        }
        if(len < hdr.headerBytes) return false;

        std::size_t p = kWaveV1HeaderBytes;
        meta.sampleRateHz = getLe64(bytes + p); p += 8;
        meta.triggerOffsetPs = static_cast<std::int64_t>(getLe64(bytes + p)); p += 8;
        meta.timebaseNsDiv = getLe32(bytes + p); p += 4;
        meta.trigLevelUv = static_cast<std::int32_t>(getLe32(bytes + p)); p += 4;
        meta.acqMode = bytes[p++];
        meta.trigSource = bytes[p++];
        meta.trigEdge = bytes[p++];
        meta.reserved = bytes[p++];
        for(std::size_t i = 0; i < kMaxWaveChannels; ++i, p += 4) {
            meta.voltsPerDivUv[i] = getLe32(bytes + p);
        }
        for(std::size_t i = 0; i < kMaxWaveChannels; ++i, p += 4) {
            meta.offsetUv[i] = static_cast<std::int32_t>(getLe32(bytes + p));
        }
        for(std::size_t i = 0; i < kMaxWaveChannels; ++i) {
            meta.chCoupling[i] = bytes[p++];
        }
        hasMetaV2 = true;
        if(hdr.version == kWaveV2Version) {
            return true;
        }

        /* Parse 4-byte aligned TLV extension block in bytes [96 .. hdr.headerBytes) */
        hasMetaV3 = true;
        while(p < hdr.headerBytes) {
            if(p + 4U > hdr.headerBytes) return false;
            const std::uint16_t tag = getLe16(bytes + p);
            const std::uint16_t vlen = getLe16(bytes + p + 2U);
            const std::size_t aligned = (static_cast<std::size_t>(vlen) + 3U) & ~std::size_t(3U);
            const std::size_t entryStart = p;
            p += 4U;
            if(p + aligned > hdr.headerBytes) return false;

            if(tag == kWaveTlvChSampleRateHz && vlen == 32U) {
                for(std::size_t i = 0; i < kMaxWaveChannels; ++i) {
                    tlv.chSampleRateHz[i] = getLe64(bytes + p + i * 8U);
                }
                tlv.hasChSampleRate = true;
            }
            else if(tag == kWaveTlvChVoltsPerCodeNv && vlen == 32U) {
                for(std::size_t i = 0; i < kMaxWaveChannels; ++i) {
                    tlv.chVoltsPerCodeNv[i] = getLe64(bytes + p + i * 8U);
                }
                tlv.hasChVoltsPerCode = true;
            }
            else if(tag == kWaveTlvChOffsetUv && vlen == 16U) {
                for(std::size_t i = 0; i < kMaxWaveChannels; ++i) {
                    tlv.chOffsetUv[i] = static_cast<std::int32_t>(getLe32(bytes + p + i * 4U));
                }
                tlv.hasChOffsetUv = true;
            }
            else if(tag == kWaveTlvTriggerOffsetPs && vlen == 8U) {
                tlv.triggerOffsetPs = static_cast<std::int64_t>(getLe64(bytes + p));
                tlv.hasTriggerOffsetPs = true;
            }
            else if(tag == kWaveTlvAcqSubMode && vlen >= 2U) {
                tlv.acqSubMode = bytes[p];
                tlv.avgCount = bytes[p + 1U];
                tlv.hasAcqSubMode = true;
            }
            else if(tag == kWaveTlvHeaderCrc32 && vlen == 4U) {
                const std::uint32_t expected = getLe32(bytes + p);
                const std::uint32_t actual = ieeeCrc32(bytes, entryStart);
                tlv.headerCrcChecked = true;
                tlv.headerCrcValid = (expected == actual);
                if(!tlv.headerCrcValid) return false;
            }
            /* Unknown TLV tags are safely skipped for forward compatibility. */
            p += aligned;
        }
        if((hdr.flags & kWaveFlagHeaderCrc) != 0U && !tlv.headerCrcChecked) {
            tlv.headerCrcChecked = true;
            tlv.headerCrcValid = false;
            return false;
        }
        return true;
    }
    return false;
}

bool parseWaveHeader(const std::uint8_t* bytes, std::size_t len, WaveHeader& hdr,
                     WaveMetaV2& meta, bool& hasMetaV2)
{
    WaveMetaV3Tlv tlv{};
    bool hasV3 = false;
    return parseWaveHeaderV3(bytes, len, hdr, meta, hasMetaV2, tlv, hasV3);
}

bool decodeWaveFrame(const std::uint8_t* frameBytes, std::size_t frameLen,
                     const std::array<double, kMaxWaveChannels>& fallbackVoltsPerDiv,
                     double fallbackTimebaseSecPerDiv, double fallbackSampleRateHz,
                     DecodedWaveFrame& out)
{
    WaveHeader hdr{};
    WaveMetaV2 meta{};
    WaveMetaV3Tlv tlv{};
    bool hasMetaV2 = false;
    bool hasMetaV3 = false;
    if(!parseWaveHeaderV3(frameBytes, frameLen, hdr, meta, hasMetaV2, tlv, hasMetaV3)) {
        if(tlv.headerCrcChecked && !tlv.headerCrcValid) {
            out.crcChecked = true;
            out.crcValid = false;
        }
        return false;
    }
    if(frameLen < static_cast<std::size_t>(hdr.headerBytes) + hdr.payloadBytes) {
        return false;
    }
    const std::size_t activeCh = countActiveChannels(hdr.channelMask);
    const std::size_t bytesPerSample = (hdr.sampleFormat == 1U) ? 2U : 1U;
    if(activeCh == 0 || hdr.pointCount == 0 || hdr.pointCount > kMaxWaveDepth ||
       (hdr.sampleFormat != 0U && hdr.sampleFormat != 1U)) {
        return false;
    }
    const std::size_t expectedPayload = activeCh * hdr.pointCount * bytesPerSample;
    if(hdr.payloadBytes != expectedPayload) {
        return false;
    }

    const std::uint8_t* payload = frameBytes + hdr.headerBytes;
    const bool crcChecked = (hdr.flags & kWaveFlagCrcValid) != 0U;
    bool crcValid = true;
    if(crcChecked) {
        crcValid = (ieeeCrc32(payload, hdr.payloadBytes) == hdr.payloadCrc32);
        if(!crcValid) {
            out.header = hdr;
            out.hasMetaV2 = hasMetaV2;
            out.meta = meta;
            out.hasMetaV3 = hasMetaV3;
            out.metaV3 = tlv;
            out.crcChecked = true;
            out.crcValid = false;
            return false;
        }
    }

    out.header = hdr;
    out.hasMetaV2 = hasMetaV2;
    out.meta = meta;
    out.hasMetaV3 = hasMetaV3;
    out.metaV3 = tlv;
    out.crcChecked = crcChecked || tlv.headerCrcChecked;
    out.crcValid = crcValid && tlv.headerCrcValid;
    out.pointsPerChannel = hdr.pointCount;
    out.channelPresent.fill(false);

    const double tbSec = (hasMetaV2 && meta.timebaseNsDiv > 0)
                             ? static_cast<double>(meta.timebaseNsDiv) * 1e-9
                             : (fallbackTimebaseSecPerDiv > 0.0 ? fallbackTimebaseSecPerDiv : 1e-6);
    const double windowSeconds = 10.0 * tbSec;
    double nominalRate = (hasMetaV2 && meta.sampleRateHz > 0)
                             ? static_cast<double>(meta.sampleRateHz)
                             : (fallbackSampleRateHz > 0.0 ? fallbackSampleRateHz : 100.0e6);
    if(hasMetaV3 && tlv.hasChSampleRate) {
        for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
            if((hdr.channelMask & (1U << ch)) != 0U && tlv.chSampleRateHz[ch] > 0U) {
                nominalRate = static_cast<double>(tlv.chSampleRateHz[ch]);
                break;
            }
        }
    }
    const double rawSpan = (hdr.pointCount > 1)
                               ? static_cast<double>(hdr.pointCount - 1) / nominalRate
                               : windowSeconds;
    /* V1 frames (and display-window frames whose raw span differs from the 10-div grid) map
       evenly across all 10 horizontal divisions so frequency & horizontal scale stay exact. */
    double effectiveRate = nominalRate;
    if(hdr.pointCount > 1 && windowSeconds > 0.0 &&
       (!hasMetaV2 || rawSpan < windowSeconds * 0.85 || rawSpan > windowSeconds * 1.15)) {
        effectiveRate = static_cast<double>(hdr.pointCount - 1) / windowSeconds;
    }
    out.adcSampleRateHz = nominalRate;
    out.effectiveSampleRateHz = effectiveRate;
    const std::int64_t trigOffPs = (hasMetaV3 && tlv.hasTriggerOffsetPs)
                                       ? tlv.triggerOffsetPs
                                       : (hasMetaV2 ? meta.triggerOffsetPs : 0);
    const double trigOffSec = static_cast<double>(trigOffPs) * 1e-12;
    out.triggerTimeSeconds =
        ((hdr.pointCount > 1) ? 0.5 * static_cast<double>(hdr.pointCount - 1) / effectiveRate : 0.0) +
        trigOffSec;

    std::size_t cursor = 0;
    for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
        const double chVoltsDiv =
            (hasMetaV2 && meta.voltsPerDivUv[ch] > 0)
                ? static_cast<double>(meta.voltsPerDivUv[ch]) * 1e-6
                : (fallbackVoltsPerDiv[ch] > 0.0 ? fallbackVoltsPerDiv[ch] : 0.2);
        const double chOffsetV = (hasMetaV3 && tlv.hasChOffsetUv)
                                     ? static_cast<double>(tlv.chOffsetUv[ch]) * 1e-6
                                     : (hasMetaV2 ? static_cast<double>(meta.offsetUv[ch]) * 1e-6 : 0.0);
        const double voltsPerCode = (hasMetaV3 && tlv.hasChVoltsPerCode && tlv.chVoltsPerCodeNv[ch] > 0U)
                                        ? static_cast<double>(tlv.chVoltsPerCodeNv[ch]) * 1e-9
                                        : ((5.0 * chVoltsDiv) / 125.0);
        out.voltsPerCode[ch] = voltsPerCode;
        out.offsetVolts[ch] = chOffsetV;

        if((hdr.channelMask & (1U << ch)) == 0U) {
            out.samplesQ88[ch].fill(0);
            out.measurements[ch] = {0.0, 0.0, 0.0, 0.0};
            continue;
        }
        out.channelPresent[ch] = true;
        auto* dst = out.samplesQ88[ch].data();
        if(hdr.sampleFormat == 0U) {
            for(std::size_t i = 0; i < hdr.pointCount; ++i) {
                const auto s = static_cast<std::int8_t>(payload[cursor++]);
                dst[i] = static_cast<std::int16_t>(static_cast<int>(s) * 256);
            }
        }
        else {
            for(std::size_t i = 0; i < hdr.pointCount; ++i) {
                dst[i] = static_cast<std::int16_t>(getLe16(payload + cursor));
                cursor += 2;
            }
        }
        out.measurements[ch] = computeChannelMeasurements(
            dst, hdr.pointCount, voltsPerCode, chOffsetV, effectiveRate);
    }
    return true;
}

bool parseStateJson(std::string_view text, RemoteScopeState& out)
{
    while(!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) {
        text.remove_prefix(1);
    }
    while(!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    if(text.size() < 2 || text.front() != '{' || text.back() != '}') {
        return false;
    }
    RemoteScopeState parsed{};
    std::string_view acq;
    if(extractJsonString(text, "\"acq\"", acq)) {
        if(acq == "RUN") parsed.acqMode = 1;
        else if(acq == "SINGLE") parsed.acqMode = 2;
        else parsed.acqMode = 0;
    }
    else {
        return false;
    }

    std::int64_t num = 0;
    if(extractJsonInt(text, "\"rate\"", num) && num > 0) {
        parsed.sampleRateHz = static_cast<std::uint64_t>(num);
    }
    if(extractJsonInt(text, "\"depth\"", num) && num > 0) {
        parsed.depthPoints = static_cast<std::uint32_t>(num);
    }
    if(extractJsonInt(text, "\"tb_ns\"", num) && num > 0) {
        parsed.timebaseNsDiv = static_cast<std::uint32_t>(num);
    }
    if(extractJsonInt(text, "\"mask\"", num) && num >= 0) {
        parsed.channelMask = static_cast<std::uint8_t>(num & 0x0F);
    }
    if(extractJsonInt(text, "\"trig_src\"", num) && num >= 1 && num <= 4) {
        parsed.trigSource = static_cast<std::uint8_t>(num - 1);
    }
    if(extractJsonInt(text, "\"trig_mv\"", num)) {
        parsed.trigLevelMv = static_cast<std::int32_t>(num);
    }
    std::string_view edge;
    if(extractJsonString(text, "\"trig_edge\"", edge)) {
        if(edge == "FALL") {
            parsed.trigRising = false;
            parsed.trigEdge = 1;
        }
        else if(edge == "BOTH") {
            parsed.trigRising = true;
            parsed.trigEdge = 2;
        }
        else {
            parsed.trigRising = true;
            parsed.trigEdge = 0;
        }
    }
    if(extractJsonInt(text, "\"crc\"", num)) {
        parsed.crcEnabled = (num != 0);
    }
    if(extractJsonInt(text, "\"hpos\"", num)) {
        parsed.hasExtended = true;
        parsed.hposMilliDivs = static_cast<std::int32_t>(std::clamp<std::int64_t>(num, -5000, 5000));
    }
    if(extractJsonInt(text, "\"mdepth\"", num) && num >= 0 && num <= 4) {
        parsed.hasExtended = true;
        parsed.memoryDepth = static_cast<std::uint8_t>(num);
    }
    if(extractJsonInt(text, "\"srate\"", num) && num >= 0 && num <= 11) {
        parsed.hasExtended = true;
        parsed.hasManualSampleRate = true;
        parsed.manualSampleRateIndex = static_cast<std::uint8_t>(num);
    }
    if(extractJsonInt(text, "\"spts\"", num) && num >= 0 && num <= 2) {
        parsed.hasExtended = true;
        parsed.hasSpecPoints = true;
        parsed.spectrumFftSize = static_cast<std::uint8_t>(num);
    }
    if(extractJsonInt(text, "\"swin\"", num) && num >= 0 && num <= 6) {
        parsed.hasExtended = true;
        parsed.hasSpecWin = true;
        parsed.spectrumWindow = static_cast<std::uint8_t>(num);
    }
    if(extractJsonInt(text, "\"savg\"", num) && num >= 0 && num <= 3) {
        parsed.hasExtended = true;
        parsed.hasSpecAvg = true;
        parsed.spectrumAvgMode = static_cast<std::uint8_t>(num);
    }
    if(extractJsonInt(text, "\"sspan\"", num) && num >= 0 && num <= 9) {
        parsed.hasExtended = true;
        parsed.hasSpecSpan = true;
        parsed.spectrumSpanIndex = static_cast<std::uint8_t>(num);
    }
    if(extractJsonInt(text, "\"atype\"", num) && num >= 0 && num <= 4) {
        parsed.hasExtended = true;
        parsed.acqType = static_cast<std::uint8_t>(num);
    }
    if(extractJsonInt(text, "\"ttype\"", num) && num >= 0 && num <= 4) {
        parsed.hasExtended = true;
        parsed.trigType = static_cast<std::uint8_t>(num);
    }
    if(extractJsonInt(text, "\"pers\"", num) && num >= 0 && num <= 2) {
        parsed.hasExtended = true;
        parsed.persistence = static_cast<std::uint8_t>(num);
    }
    if(extractJsonInt(text, "\"style\"", num) && num >= 0 && num <= 1) {
        parsed.hasExtended = true;
        parsed.traceStyle = static_cast<std::uint8_t>(num);
    }
    if(extractJsonInt(text, "\"int\"", num) && num >= 0 && num <= 100) {
        parsed.hasExtended = true;
        parsed.intensity = static_cast<std::int32_t>(num);
    }
    if(extractJsonInt(text, "\"xy\"", num)) {
        parsed.hasExtended = true;
        parsed.xyMode = (num != 0);
    }
    if(extractJsonInt(text, "\"ref\"", num)) {
        parsed.hasExtended = true;
        parsed.refEnabled = (num != 0);
    }
    if(extractJsonInt(text, "\"rval\"", num)) {
        parsed.hasExtended = true;
        parsed.refValid = (num != 0);
    }
    if(extractJsonInt(text, "\"rgen\"", num) && num >= 0) {
        parsed.hasExtended = true;
        parsed.refGen = static_cast<std::uint32_t>(num);
    }
    bool hasRefCh = false;
    if(extractJsonInt(text, "\"rch\"", num) && num >= 0 && num <= 4) {
        parsed.hasExtended = true;
        parsed.refChannel = static_cast<std::uint8_t>(num);
        hasRefCh = true;
    }
    if(extractJsonInt(text, "\"rsrc\"", num) && num >= 0 && num <= 4) {
        parsed.hasExtended = true;
        parsed.refSource = static_cast<std::uint8_t>(num);
        if(!hasRefCh) parsed.refChannel = parsed.refSource;
    }
    if(extractJsonInt(text, "\"math\"", num)) {
        parsed.hasExtended = true;
        parsed.mathEnabled = (num != 0);
    }
    if(extractJsonInt(text, "\"mop\"", num) && num >= 0 && num <= 9) {
        parsed.hasExtended = true;
        parsed.mathOp = static_cast<std::uint8_t>(num);
    }
    if(extractJsonInt(text, "\"lang\"", num)) {
        parsed.hasExtended = true;
        parsed.chinese = (num != 0);
    }

    const auto ctbPos = text.find("\"ctb\"");
    if(ctbPos != std::string_view::npos) {
        const auto lb = text.find('[', ctbPos);
        const auto rb = (lb != std::string_view::npos) ? text.find(']', lb) : std::string_view::npos;
        if(lb != std::string_view::npos && rb != std::string_view::npos) {
            std::size_t scan = lb + 1;
            std::size_t idx = 0;
            while(scan < rb && idx < kMaxWaveChannels) {
                while(scan < rb && (text[scan] == ' ' || text[scan] == ',')) ++scan;
                if(scan >= rb) break;
                char buf[24]{};
                std::size_t n = 0;
                while(scan < rb && n + 1 < sizeof(buf) && text[scan] != ',' && text[scan] != ']') {
                    buf[n++] = text[scan++];
                }
                char* end = nullptr;
                const long v = std::strtol(buf, &end, 10);
                if(end != buf && v >= 0 && v < static_cast<long>(kTimebaseCount)) {
                    parsed.channelTimebaseIndex[idx] = static_cast<std::int8_t>(v);
                }
                ++idx;
            }
            if(idx == kMaxWaveChannels) {
                parsed.hasExtended = true;
                parsed.hasChannelTimebases = true;
            }
        }
    }

    const auto measPos = text.find("\"meas\"");
    if(measPos != std::string_view::npos) {
        std::size_t scan = measPos;
        std::size_t parsedCh = 0;
        const auto outerLb = text.find('[', scan);
        if(outerLb != std::string_view::npos) {
            scan = outerLb + 1;
            for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
                const auto lb = text.find('[', scan);
                const auto rb = (lb != std::string_view::npos) ? text.find(']', lb) : std::string_view::npos;
                if(lb == std::string_view::npos || rb == std::string_view::npos) break;
                long vals[4]{0, 0, 0, 0};
                std::size_t p = lb + 1;
                std::size_t k = 0;
                while(p < rb && k < 4U) {
                    while(p < rb && (text[p] == ' ' || text[p] == ',')) ++p;
                    if(p >= rb) break;
                    char buf[32]{};
                    std::size_t n = 0;
                    while(p < rb && n + 1 < sizeof(buf) && text[p] != ',' && text[p] != ']') {
                        buf[n++] = text[p++];
                    }
                    char* end = nullptr;
                    const long v = std::strtol(buf, &end, 10);
                    if(end != buf) vals[k] = v;
                    ++k;
                }
                if(k == 4U) {
                    parsed.meas[ch].frequencyHz = static_cast<double>(std::max<long>(0, vals[0]));
                    parsed.meas[ch].peakToPeakVolts = static_cast<double>(std::max<long>(0, vals[1])) * 1e-6;
                    parsed.meas[ch].rmsVolts = static_cast<double>(std::max<long>(0, vals[2])) * 1e-6;
                    parsed.meas[ch].meanVolts = static_cast<double>(vals[3]) * 1e-6;
                    ++parsedCh;
                }
                scan = rb + 1;
            }
        }
        if(parsedCh == kMaxWaveChannels) {
            parsed.hasMeas = true;
        }
    }

    const auto chPos = text.find("\"ch\"");
    if(chPos != std::string_view::npos) {
        std::size_t scan = chPos;
        for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
            const auto open = text.find('{', scan);
            const auto close = (open != std::string_view::npos) ? text.find('}', open) : std::string_view::npos;
            if(open == std::string_view::npos || close == std::string_view::npos) break;
            const auto obj = text.substr(open, close - open + 1);
            bool onBool = false;
            bool invBool = false;
            std::int64_t mvVal = 200;
            std::int64_t offVal = 0;
            std::int64_t cVal = 0;
            std::int64_t pVal = 1;
            if(extractJsonBoolOrInt(obj, "\"on\"", onBool)) parsed.channels[ch].enabled = onBool;
            if(extractJsonInt(obj, "\"mv\"", mvVal) && mvVal > 0) {
                parsed.channels[ch].voltsPerDivMv = static_cast<std::uint32_t>(mvVal);
            }
            if(extractJsonInt(obj, "\"off\"", offVal)) {
                parsed.channels[ch].offsetMv = static_cast<std::int32_t>(offVal);
            }
            if(extractJsonInt(obj, "\"c\"", cVal) && cVal >= 0 && cVal <= 2) {
                parsed.channels[ch].coupling = static_cast<std::uint8_t>(cVal);
            }
            if(extractJsonBoolOrInt(obj, "\"inv\"", invBool)) {
                parsed.channels[ch].invert = invBool;
            }
            if(extractJsonInt(obj, "\"p\"", pVal) && (pVal == 1 || pVal == 10 || pVal == 100 || pVal == 1000)) {
                parsed.channels[ch].probeRatio = static_cast<std::uint16_t>(pVal);
            }
            scan = close + 1;
        }
    }
    else {
        for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
            parsed.channels[ch].enabled = ((parsed.channelMask >> ch) & 1U) != 0U;
        }
    }

    const auto lblsPos = text.find("\"lbls\"");
    if(lblsPos != std::string_view::npos) {
        const auto outerLb = text.find('[', lblsPos);
        if(outerLb != std::string_view::npos) {
            std::size_t scan = outerLb + 1;
            std::size_t parsedLbl = 0;
            for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
                const auto lb = text.find('[', scan);
                if(lb == std::string_view::npos) break;
                const auto q0 = text.find('"', lb + 1);
                if(q0 == std::string_view::npos) break;
                char txtBuf[49]{};
                std::size_t txtLen = 0;
                std::size_t p = q0 + 1;
                while(p < text.size() && text[p] != '"') {
                    char c = text[p++];
                    if(c == '\\' && p < text.size()) {
                        c = text[p++];
                    }
                    if(txtLen < 48U) {
                        txtBuf[txtLen++] = c;
                    }
                }
                if(p >= text.size()) break;
                ++p; /* skip closing '"' */
                const auto rb = text.find(']', p);
                if(rb == std::string_view::npos) break;
                long xy[2]{180, 120};
                std::size_t k = 0;
                while(p < rb && k < 2U) {
                    while(p < rb && (text[p] == ' ' || text[p] == ',')) ++p;
                    if(p >= rb) break;
                    char numBuf[24]{};
                    std::size_t n = 0;
                    while(p < rb && n + 1 < sizeof(numBuf) && text[p] != ',' && text[p] != ']') {
                        numBuf[n++] = text[p++];
                    }
                    char* end = nullptr;
                    const long v = std::strtol(numBuf, &end, 10);
                    if(end != numBuf) xy[k] = v;
                    ++k;
                }
                if(k == 2U) {
                    parsed.labels[ch] = FixedString<48>(std::string_view(txtBuf, txtLen));
                    parsed.labelPosX[ch] = static_cast<std::uint16_t>(std::clamp<long>(xy[0], 0L, 1000L));
                    parsed.labelPosY[ch] = static_cast<std::uint16_t>(std::clamp<long>(xy[1], 0L, 1000L));
                    ++parsedLbl;
                }
                scan = rb + 1;
            }
            if(parsedLbl == kMaxWaveChannels) {
                parsed.hasExtended = true;
                parsed.hasLabels = true;
            }
        }
    }

    parsed.valid = true;
    out = parsed;
    return true;
}

bool parseRefLine(std::string_view text, RemoteRefData& out)
{
    out = RemoteRefData{};
    while(!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) {
        text.remove_prefix(1);
    }
    while(!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    if(text.size() < 2 || text[0] != 'R' || text[1] != ' ') {
        return false;
    }
    std::string buf(text);
    unsigned ch = 0, peak = 0, inv = 0;
    unsigned long genBits = 0;
    unsigned long long vsBits = 0, t0Bits = 0, spBits = 0;
    unsigned long vdBits = 0, sdBits = 0;
    int hexPos = 0;
    if(std::sscanf(buf.c_str(), "R %u %u %u %lX %llX %llX %llX %lX %lX %n",
                   &ch, &peak, &inv, &genBits, &vsBits, &t0Bits, &spBits, &vdBits, &sdBits, &hexPos) != 9) {
        return false;
    }
    if(ch > 4U || hexPos <= 0) return false;
    const std::size_t expectedHex = RemoteRefData::kSampleCount * 4U;
    if(buf.size() < static_cast<std::size_t>(hexPos) + expectedHex) {
        return false;
    }
    auto hexVal = [](char c) -> int {
        if(c >= '0' && c <= '9') return c - '0';
        if(c >= 'A' && c <= 'F') return 10 + (c - 'A');
        if(c >= 'a' && c <= 'f') return 10 + (c - 'a');
        return -1;
    };
    RemoteRefData parsed{};
    parsed.channel = static_cast<std::uint8_t>(ch);
    parsed.peakMode = (peak != 0U);
    parsed.inverted = (inv != 0U);
    parsed.refGeneration = static_cast<std::uint32_t>(genBits);
    std::uint64_t vsU64 = static_cast<std::uint64_t>(vsBits);
    std::uint64_t t0U64 = static_cast<std::uint64_t>(t0Bits);
    std::uint64_t spU64 = static_cast<std::uint64_t>(spBits);
    std::uint32_t vdU32 = static_cast<std::uint32_t>(vdBits);
    std::uint32_t sdU32 = static_cast<std::uint32_t>(sdBits);
    std::memcpy(&parsed.voltageScale, &vsU64, sizeof(parsed.voltageScale));
    std::memcpy(&parsed.startTime, &t0U64, sizeof(parsed.startTime));
    std::memcpy(&parsed.spanSeconds, &spU64, sizeof(parsed.spanSeconds));
    std::memcpy(&parsed.voltsPerDiv, &vdU32, sizeof(parsed.voltsPerDiv));
    std::memcpy(&parsed.secPerDiv, &sdU32, sizeof(parsed.secPerDiv));
    if(!std::isfinite(parsed.voltageScale) || parsed.voltageScale <= 0.0 ||
       !std::isfinite(parsed.startTime) || !std::isfinite(parsed.spanSeconds) || parsed.spanSeconds <= 0.0 ||
       !std::isfinite(parsed.voltsPerDiv) || parsed.voltsPerDiv <= 0.0f ||
       !std::isfinite(parsed.secPerDiv) || parsed.secPerDiv <= 0.0f) {
        return false;
    }
    const char* hp = buf.c_str() + hexPos;
    for(std::size_t i = 0; i < RemoteRefData::kSampleCount; ++i) {
        const int h3 = hexVal(hp[i * 4U]);
        const int h2 = hexVal(hp[i * 4U + 1U]);
        const int h1 = hexVal(hp[i * 4U + 2U]);
        const int h0 = hexVal(hp[i * 4U + 3U]);
        if(h3 < 0 || h2 < 0 || h1 < 0 || h0 < 0) return false;
        const std::uint16_t u = static_cast<std::uint16_t>((h3 << 12) | (h2 << 8) | (h1 << 4) | h0);
        parsed.samples[i] = static_cast<std::int16_t>(u);
    }
    parsed.valid = true;
    out = parsed;
    return true;
}

} // namespace freescope::pc_host
