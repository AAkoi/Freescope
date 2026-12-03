#include "pc_host/usb3_virtual_device.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <thread>

namespace freescope::pc_host {
namespace {

constexpr double kPi = 3.14159265358979323846;

void putLe16(std::uint8_t* p, std::uint16_t v)
{
    p[0] = static_cast<std::uint8_t>(v & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFU);
}

} // namespace

VirtualCh32Device::VirtualCh32Device(int streamFps, int streamDepth, bool crcEnabled)
    : streamFps_(std::clamp(streamFps, 1, 240))
    , streamDepth_(std::clamp(streamDepth, 64, static_cast<int>(kMaxWaveDepth)))
    , crcEnabled_(crcEnabled)
    , bridgeRing_(512U * 1024U, 0U)
{
    (void)ch32_bridge_init(&bridge_, bridgeRing_.data(), bridgeRing_.size(), 12U);
    ch32_bridge_on_hotplug(&bridge_, 1);

    remoteState_.valid = true;
    remoteState_.acqMode = 1;
    remoteState_.sampleRateHz = 250000000ULL;
    remoteState_.depthPoints = static_cast<std::uint32_t>(streamDepth_);
    remoteState_.timebaseNsDiv = 1000U;
    remoteState_.channelMask = 0x0FU;
    remoteState_.trigSource = 0;
    remoteState_.trigLevelMv = 0;
    remoteState_.trigRising = true;
    remoteState_.trigEdge = 0;
    remoteState_.crcEnabled = crcEnabled_;
    for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
        remoteState_.channels[ch].enabled = true;
        remoteState_.channels[ch].voltsPerDivMv = (ch == 0) ? 200U : 500U;
        remoteState_.channels[ch].offsetMv = 0;
        remoteState_.channels[ch].coupling = 0;
    }
}

bool VirtualCh32Device::open()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if(!attached_.load(std::memory_order_acquire)) return false;
    open_ = true;
    ch32_bridge_on_hotplug(&bridge_, 1);
    return true;
}

void VirtualCh32Device::close()
{
    std::lock_guard<std::mutex> lock(mutex_);
    open_ = false;
    ch32_bridge_on_hotplug(&bridge_, 0);
}

bool VirtualCh32Device::isAttached() const
{
    return attached_.load(std::memory_order_acquire);
}

std::string VirtualCh32Device::endpointDescription() const
{
    return "usb3://virtual-ch32-v3 (EP 0x81/0x01)";
}

void VirtualCh32Device::setAttached(bool attached)
{
    std::lock_guard<std::mutex> lock(mutex_);
    attached_.store(attached, std::memory_order_release);
    ch32_bridge_on_hotplug(&bridge_, attached ? 1 : 0);
}

void VirtualCh32Device::injectDropNextFrame()
{
    std::lock_guard<std::mutex> lock(mutex_);
    dropNext_ = true;
}

void VirtualCh32Device::injectSeqJumpOnce(std::uint32_t jump)
{
    std::lock_guard<std::mutex> lock(mutex_);
    seqJumpPending_ = (jump == 0U) ? 1U : jump;
}

void VirtualCh32Device::injectCrcCorruptNextFrame()
{
    std::lock_guard<std::mutex> lock(mutex_);
    corruptCrcNext_ = true;
}

void VirtualCh32Device::injectDeepChunkCrcCorruptOnce()
{
    std::lock_guard<std::mutex> lock(mutex_);
    corruptDeepCrcOnce_ = true;
}

void VirtualCh32Device::injectDeepDisconnectAtOffset(std::uint32_t pointOffset)
{
    std::lock_guard<std::mutex> lock(mutex_);
    deepDisconnectOffset_ = pointOffset;
}

Ch32BridgeStats VirtualCh32Device::bridgeStats() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return bridge_.stats;
}

std::int16_t VirtualCh32Device::deepSampleQ88(std::uint32_t pointIndex, std::uint8_t channel)
{
    /* Fast deterministic integer waveform (exact across 10 Mpts without slow transcendentals) */
    const std::uint32_t period = 64U + static_cast<std::uint32_t>(channel) * 32U;
    const std::uint32_t phase = pointIndex % period;
    const std::int32_t half = static_cast<std::int32_t>(period / 2U);
    const std::int32_t tri = (static_cast<std::int32_t>(phase) < half)
                                 ? (static_cast<std::int32_t>(phase) * 2 - half)
                                 : ((static_cast<std::int32_t>(period) - static_cast<std::int32_t>(phase)) * 2 - half);
    const std::int32_t q88 = (tri * 12800) / (half > 0 ? half : 1);
    return static_cast<std::int16_t>(std::clamp<std::int32_t>(q88, -32768, 32767));
}

std::size_t VirtualCh32Device::buildV3WaveFrame(std::uint32_t seq, std::uint8_t* outBuf, std::size_t cap)
{
    const std::uint8_t chMask = remoteState_.channelMask;
    const std::size_t activeCh = countActiveChannels(chMask);
    const std::uint32_t pts = remoteState_.depthPoints;
    const std::size_t payloadBytes = activeCh * pts * sizeof(std::int16_t);

    WaveMetaV2 meta{};
    meta.sampleRateHz = remoteState_.sampleRateHz;
    meta.triggerOffsetPs = -250000;
    meta.timebaseNsDiv = remoteState_.timebaseNsDiv;
    meta.trigLevelUv = remoteState_.trigLevelMv * 1000;
    meta.acqMode = remoteState_.acqMode;
    meta.trigSource = remoteState_.trigSource;
    meta.trigEdge = remoteState_.trigEdge;
    for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
        meta.voltsPerDivUv[ch] = remoteState_.channels[ch].voltsPerDivMv * 1000U;
        meta.offsetUv[ch] = remoteState_.channels[ch].offsetMv * 1000;
        meta.chCoupling[ch] = remoteState_.channels[ch].coupling;
    }

    WaveMetaV3Tlv tlv{};
    tlv.hasChSampleRate = true;
    tlv.hasChVoltsPerCode = true;
    tlv.hasChOffsetUv = true;
    tlv.hasTriggerOffsetPs = true;
    tlv.hasAcqSubMode = true;
    tlv.triggerOffsetPs = -250000;
    tlv.acqSubMode = 2U; /* HighRes */
    tlv.avgCount = 4U;
    for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
        tlv.chSampleRateHz[ch] = remoteState_.sampleRateHz;
        /* Exact 5.0 * V/div / 125 converted to nanovolts per code */
        tlv.chVoltsPerCodeNv[ch] = static_cast<std::uint64_t>(meta.voltsPerDivUv[ch]) * 40ULL;
        tlv.chOffsetUv[ch] = meta.offsetUv[ch];
    }

    WaveHeader hdr{};
    hdr.magic = kWaveMagic;
    hdr.version = kWaveV3Version;
    hdr.seq = seq;
    hdr.timestampUs = seq * 16667U;
    hdr.channelMask = chMask;
    hdr.sampleFormat = 1U; /* int16 Q8.8 */
    hdr.flags = kWaveFlagTriggered | (crcEnabled_ ? kWaveFlagCrcValid : 0U);
    hdr.pointCount = pts;
    hdr.payloadBytes = static_cast<std::uint32_t>(payloadBytes);

    /* Pack header once to obtain exact v3 header length, fill payload, compute CRC, finalize header */
    const std::size_t hdrBytes = packWaveHeaderV3(hdr, meta, tlv, true, outBuf, cap);
    if(hdrBytes == 0U || hdrBytes + payloadBytes > cap) return 0U;

    std::uint8_t* pl = outBuf + hdrBytes;
    std::size_t cursor = 0U;
    for(std::size_t ch = 0; ch < kMaxWaveChannels; ++ch) {
        if((chMask & (1U << ch)) == 0U) continue;
        const double cycles = 5.0 + static_cast<double>(ch) * 2.0;
        const double phaseOff = static_cast<double>(seq % 16U) * 0.05;
        for(std::uint32_t i = 0; i < pts; ++i) {
            const double angle = 2.0 * kPi * cycles * static_cast<double>(i) / static_cast<double>(pts) + phaseOff;
            const auto q88 = static_cast<std::int16_t>(std::lround(50.0 * 256.0 * std::sin(angle)));
            putLe16(pl + cursor, static_cast<std::uint16_t>(q88));
            cursor += 2U;
        }
    }

    hdr.payloadCrc32 = crcEnabled_ ? ieeeCrc32(pl, payloadBytes) : 0U;
    if(packWaveHeaderV3(hdr, meta, tlv, true, outBuf, cap) != hdrBytes) return 0U;
    return hdrBytes + payloadBytes;
}

Usb3BulkStatus VirtualCh32Device::bulkInFrame(std::uint8_t* outBuf, std::size_t cap,
                                              std::size_t& outLen, int timeoutMs)
{
    outLen = 0;
    if(!attached_.load(std::memory_order_acquire)) {
        return Usb3BulkStatus::DeviceRemoved;
    }

    const int sleepMs = std::max(1, std::min(timeoutMs, 1000 / std::max(1, streamFps_)));
    std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));

    std::lock_guard<std::mutex> lock(mutex_);
    if(!attached_.load(std::memory_order_acquire)) {
        return Usb3BulkStatus::DeviceRemoved;
    }
    if(!open_) {
        return Usb3BulkStatus::IoError;
    }

    if(dropNext_) {
        dropNext_ = false;
        ++nextSeq_; /* simulate dropped frame on wire */
    }
    if(seqJumpPending_ > 0U) {
        nextSeq_ += seqJumpPending_;
        seqJumpPending_ = 0U;
    }

    std::vector<std::uint8_t> tmp(kMaxWaveFrameBytes);
    const std::size_t frameLen = buildV3WaveFrame(nextSeq_++, tmp.data(), tmp.size());
    if(frameLen == 0U) return Usb3BulkStatus::IoError;

    if(corruptCrcNext_) {
        corruptCrcNext_ = false;
        tmp[frameLen - 1U] ^= 0x5AU;
    }

    /* Route frame through portable pure-C CH32 FIFO bridge (enforces credits & overflow semantics) */
    ch32_bridge_grant_credits(&bridge_, 1U);
    if(ch32_bridge_push_in_frame(&bridge_, tmp.data(), frameLen) != 0) {
        return Usb3BulkStatus::IoError;
    }
    const int popRc = ch32_bridge_pop_in_frame(&bridge_, outBuf, cap, &outLen);
    if(popRc != 1) {
        return Usb3BulkStatus::IoError;
    }
    return Usb3BulkStatus::Ok;
}

bool VirtualCh32Device::controlRoundTrip(std::string_view command, std::string& response)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if(!attached_.load(std::memory_order_acquire) || !open_) {
        response = "ERR DEVICE_REMOVED";
        return false;
    }
    if(command == "*IDN?") {
        response = "Freescope,CH32H417-VirtualUSB3,0001,v3.0-tlv";
        return true;
    }
    if(command == "STATE?") {
        char buf[512]{};
        std::snprintf(buf, sizeof(buf),
                      "{\"acq_mode\":%u,\"sample_rate_hz\":%llu,\"depth\":%u,\"tb_ns\":%u,"
                      "\"ch_mask\":%u,\"trig_src\":%u,\"trig_mv\":%d,\"trig_edge\":%u,\"crc\":%u}",
                      remoteState_.acqMode,
                      static_cast<unsigned long long>(remoteState_.sampleRateHz),
                      remoteState_.depthPoints,
                      remoteState_.timebaseNsDiv,
                      remoteState_.channelMask,
                      remoteState_.trigSource,
                      remoteState_.trigLevelMv,
                      remoteState_.trigEdge,
                      remoteState_.crcEnabled ? 1U : 0U);
        response = buf;
        return true;
    }
    response = "OK";
    return true;
}

Usb3BulkStatus VirtualCh32Device::fetchDeepChunk(const Ch32FsdxHeader& req,
                                                 Ch32FsdxHeader& respHdr,
                                                 std::uint8_t* outPayload, std::size_t payloadCap)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if(!attached_.load(std::memory_order_acquire) || !open_) {
        return Usb3BulkStatus::DeviceRemoved;
    }
    if(deepDisconnectOffset_ > 0U && req.offset_points >= deepDisconnectOffset_) {
        deepDisconnectOffset_ = 0U;
        attached_.store(false, std::memory_order_release);
        ch32_bridge_on_hotplug(&bridge_, 0);
        return Usb3BulkStatus::DeviceRemoved;
    }

    const std::uint8_t chMask = static_cast<std::uint8_t>(req.channel_mask & 0x0FU);
    const std::uint8_t sampleFmt = static_cast<std::uint8_t>((req.channel_mask >> 8U) & 0xFFU);
    const std::size_t activeCh = countActiveChannels(chMask);
    const std::size_t bps = (sampleFmt == 1U) ? 2U : 1U;
    const std::size_t needed = activeCh * static_cast<std::size_t>(req.count_points) * bps;
    if(activeCh == 0U || needed > payloadCap || outPayload == nullptr) {
        return Usb3BulkStatus::IoError;
    }

    std::size_t cursor = 0U;
    for(std::uint8_t ch = 0; ch < kMaxWaveChannels; ++ch) {
        if((chMask & (1U << ch)) == 0U) continue;
        for(std::uint32_t i = 0; i < req.count_points; ++i) {
            const std::int16_t q88 = deepSampleQ88(req.offset_points + i, ch);
            if(sampleFmt == 0U) {
                outPayload[cursor++] = static_cast<std::uint8_t>(static_cast<std::int8_t>(q88 >> 8));
            }
            else {
                putLe16(outPayload + cursor, static_cast<std::uint16_t>(q88));
                cursor += 2U;
            }
        }
    }

    respHdr = req;
    respHdr.magic = CH32_FSDX_MAGIC;
    respHdr.version = CH32_FSDX_VERSION;
    respHdr.msg_type = CH32_FSDX_CHUNK;
    respHdr.payload_bytes = static_cast<std::uint32_t>(needed);
    respHdr.chunk_crc32 = ch32_crc32(outPayload, needed);

    if(corruptDeepCrcOnce_) {
        corruptDeepCrcOnce_ = false;
        outPayload[needed - 1U] ^= 0xA5U;
    }
    return Usb3BulkStatus::Ok;
}

std::uint32_t VirtualCh32Device::referenceDeepCrc32(std::uint8_t channelMask, std::uint8_t sampleFormat,
                                                    std::uint32_t totalPoints) const
{
    const std::size_t activeCh = countActiveChannels(channelMask);
    const std::size_t bps = (sampleFormat == 1U) ? 2U : 1U;
    constexpr std::uint32_t kStep = 65536U;
    std::vector<std::uint8_t> buf(activeCh * kStep * bps);
    std::uint32_t running = 0U;

    for(std::uint32_t off = 0U; off < totalPoints; off += kStep) {
        const std::uint32_t cnt = std::min(kStep, totalPoints - off);
        std::size_t cursor = 0U;
        for(std::uint8_t ch = 0; ch < kMaxWaveChannels; ++ch) {
            if((channelMask & (1U << ch)) == 0U) continue;
            for(std::uint32_t i = 0; i < cnt; ++i) {
                const std::int16_t q88 = deepSampleQ88(off + i, ch);
                if(sampleFormat == 0U) {
                    buf[cursor++] = static_cast<std::uint8_t>(static_cast<std::int8_t>(q88 >> 8));
                }
                else {
                    putLe16(buf.data() + cursor, static_cast<std::uint16_t>(q88));
                    cursor += 2U;
                }
            }
        }
        running = ch32_crc32_update(running, buf.data(), cursor);
    }
    return running;
}

DeepExportResult runResumableDeepExport(IUsb3BulkBackend& backend,
                                        const DeepExportRequest& req,
                                        DeepExportResult* resumeFrom,
                                        const std::string& outBinPath,
                                        const std::string& outCsvPath,
                                        std::uint32_t maxCsvRows,
                                        const std::atomic<bool>* cancelFlag)
{
    DeepExportResult res = (resumeFrom != nullptr) ? *resumeFrom : DeepExportResult{};
    const std::size_t activeCh = countActiveChannels(req.channelMask);
    const std::size_t bps = (req.sampleFormat == 1U) ? 2U : 1U;
    if(activeCh == 0U || req.totalPoints == 0U || req.chunkPoints == 0U) {
        return res;
    }

    std::ofstream binOut;
    if(!outBinPath.empty()) {
        const auto mode = (res.verifiedPoints > 0U)
                              ? (std::ios::binary | std::ios::app)
                              : (std::ios::binary | std::ios::trunc);
        binOut.open(outBinPath, mode);
        if(!binOut.is_open()) {
            res.completed = false;
            res.crcMatched = false;
            res.ioError = true;
            return res;
        }
    }
    std::ofstream csvOut;
    if(!outCsvPath.empty() && res.csvRowsWritten < maxCsvRows) {
        const bool appendCsv = (res.verifiedPoints > 0U && res.csvRowsWritten > 0U);
        csvOut.open(outCsvPath, appendCsv ? std::ios::app : std::ios::trunc);
        if(!csvOut.is_open()) {
            res.completed = false;
            res.crcMatched = false;
            res.ioError = true;
            return res;
        }
        if(!appendCsv) {
            csvOut << "index,ch0_q88\n";
            if(!csvOut.good()) {
                res.completed = false;
                res.crcMatched = false;
                res.ioError = true;
                return res;
            }
        }
    }

    std::vector<std::uint8_t> chunkBuf(activeCh * req.chunkPoints * bps);
    const auto t0 = std::chrono::steady_clock::now();
    std::uint32_t offset = (res.verifiedPoints > 0U) ? res.verifiedPoints : req.startPoint;
    res.interrupted = false;
    res.ioError = false;

    while(offset < req.totalPoints) {
        if(cancelFlag != nullptr && cancelFlag->load(std::memory_order_acquire)) {
            res.interrupted = true;
            break;
        }
        const std::uint32_t count = std::min(req.chunkPoints, req.totalPoints - offset);
        Ch32FsdxHeader fsdxReq{};
        fsdxReq.magic = CH32_FSDX_MAGIC;
        fsdxReq.version = CH32_FSDX_VERSION;
        fsdxReq.msg_type = CH32_FSDX_REQ;
        fsdxReq.flags = (offset > req.startPoint) ? CH32_FSDX_FLAG_RESUMED : 0U;
        fsdxReq.transfer_id = req.transferId;
        fsdxReq.channel_mask = static_cast<std::uint32_t>(req.channelMask) |
                               (static_cast<std::uint32_t>(req.sampleFormat) << 8U);
        fsdxReq.offset_points = offset;
        fsdxReq.count_points = count;

        bool chunkOk = false;
        for(int attempt = 0; attempt < 4; ++attempt) {
            Ch32FsdxHeader respHdr{};
            const Usb3BulkStatus st = backend.fetchDeepChunk(fsdxReq, respHdr, chunkBuf.data(), chunkBuf.size());
            if(st == Usb3BulkStatus::DeviceRemoved) {
                res.interrupted = true;
                break;
            }
            if(st != Usb3BulkStatus::Ok) {
                ++res.crcRetries;
                continue;
            }
            const std::size_t expectedBytes = activeCh * count * bps;
            /* Strictly validate response header identity (msg_type, transfer_id, channel_mask, offset, count) + CRC */
            if(respHdr.magic != CH32_FSDX_MAGIC ||
               respHdr.version != CH32_FSDX_VERSION ||
               respHdr.msg_type != CH32_FSDX_CHUNK ||
               respHdr.transfer_id != fsdxReq.transfer_id ||
               respHdr.channel_mask != fsdxReq.channel_mask ||
               respHdr.offset_points != offset ||
               respHdr.count_points != count ||
               respHdr.payload_bytes != expectedBytes ||
               ch32_crc32(chunkBuf.data(), expectedBytes) != respHdr.chunk_crc32) {
                ++res.crcRetries;
                continue;
            }
            if(binOut.is_open()) {
                binOut.write(reinterpret_cast<const char*>(chunkBuf.data()),
                             static_cast<std::streamsize>(expectedBytes));
                if(!binOut.good()) {
                    res.ioError = true;
                    break;
                }
            }
            if(csvOut.is_open() && res.csvRowsWritten < maxCsvRows && req.sampleFormat == 1U) {
                const std::uint32_t take = std::min(count, maxCsvRows - res.csvRowsWritten);
                for(std::uint32_t i = 0; i < take; ++i) {
                    const auto q88 = static_cast<std::int16_t>(
                        static_cast<std::uint16_t>(chunkBuf[i * 2U]) |
                        (static_cast<std::uint16_t>(chunkBuf[i * 2U + 1U]) << 8U));
                    csvOut << (offset + i) << "," << q88 << "\n";
                    ++res.csvRowsWritten;
                }
                if(!csvOut.good()) {
                    res.ioError = true;
                    break;
                }
            }
            res.runningCrc32 = ch32_crc32_update(res.runningCrc32, chunkBuf.data(), expectedBytes);
            res.totalBytes += expectedBytes;
            ++res.chunksReceived;
            offset += count;
            res.verifiedPoints = offset;
            chunkOk = true;
            break;
        }
        if(res.interrupted || res.ioError || !chunkOk) {
            break;
        }
    }

    if(binOut.is_open()) {
        binOut.flush();
        if(!binOut.good()) res.ioError = true;
        binOut.close();
    }
    if(csvOut.is_open()) {
        csvOut.flush();
        if(!csvOut.good()) res.ioError = true;
        csvOut.close();
    }

    const auto t1 = std::chrono::steady_clock::now();
    res.elapsedSeconds += std::chrono::duration<double>(t1 - t0).count();
    if(res.elapsedSeconds > 1e-6) {
        res.loopbackMiBps = (static_cast<double>(res.totalBytes) / (1024.0 * 1024.0)) / res.elapsedSeconds;
    }

    if(!res.ioError && res.verifiedPoints >= req.totalPoints) {
        res.completed = true;
        res.expectedTotalCrc32 = backend.referenceDeepCrc32(req.channelMask, req.sampleFormat, req.totalPoints);
        res.crcMatched = (res.runningCrc32 == res.expectedTotalCrc32);
    } else {
        res.completed = false;
        res.crcMatched = false;
    }
    return res;
}

} // namespace freescope::pc_host
