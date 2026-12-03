#pragma once

#include "ch32_bridge.h"
#include "pc_host/wave_protocol.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace freescope::pc_host {

enum class Usb3BulkStatus {
    Ok = 0,
    Timeout,
    DeviceRemoved,
    IoError,
};

struct DeepExportRequest {
    std::uint32_t transferId = 1;
    std::uint8_t channelMask = 0x01;
    std::uint8_t sampleFormat = 1; /* 0 = int8, 1 = int16 Q8.8 */
    std::uint32_t startPoint = 0;
    std::uint32_t totalPoints = 10000000U;
    std::uint32_t chunkPoints = 65536U;
    std::uint32_t creditWindow = 8U;
};

struct DeepExportResult {
    bool completed = false;
    bool interrupted = false;
    bool ioError = false;
    bool crcMatched = false;
    std::uint32_t verifiedPoints = 0;
    std::uint32_t csvRowsWritten = 0;
    std::uint32_t chunksReceived = 0;
    std::uint32_t crcRetries = 0;
    std::uint64_t totalBytes = 0;
    std::uint32_t runningCrc32 = 0;
    std::uint32_t expectedTotalCrc32 = 0;
    double elapsedSeconds = 0.0;
    double loopbackMiBps = 0.0; /* In-process loopback throughput ceiling (NOT real USB3 hardware speed) */
};

/* Hardware-agnostic WinUSB / libusb-1.0 Bulk backend abstraction. */
class IUsb3BulkBackend {
public:
    virtual ~IUsb3BulkBackend() = default;

    virtual bool open() = 0;
    virtual void close() = 0;
    virtual bool isAttached() const = 0;
    virtual std::string endpointDescription() const = 0;

    virtual Usb3BulkStatus bulkInFrame(std::uint8_t* outBuf, std::size_t cap,
                                       std::size_t& outLen, int timeoutMs) = 0;
    virtual bool controlRoundTrip(std::string_view command, std::string& response) = 0;

    virtual Usb3BulkStatus fetchDeepChunk(const Ch32FsdxHeader& req,
                                          Ch32FsdxHeader& respHdr,
                                          std::uint8_t* outPayload, std::size_t payloadCap) = 0;
    virtual std::uint32_t referenceDeepCrc32(std::uint8_t channelMask, std::uint8_t sampleFormat,
                                             std::uint32_t totalPoints) const = 0;
    virtual bool isVirtualSimulation() const { return false; }
    virtual bool setVirtualAttached(bool) { return false; }
};

/* In-process virtual CH32H417 USB3 device backed by portable pure-C ch32_bridge.c.
 * Supports v3 TLV streaming, fault injection (drop / reorder / CRC / hot-unplug / slow-consumer),
 * and deterministic 10 Mpts deep memory chunked export with resume. */
class VirtualCh32Device final : public IUsb3BulkBackend {
public:
    VirtualCh32Device(int streamFps = 60, int streamDepth = 1024, bool crcEnabled = true);
    ~VirtualCh32Device() override = default;

    bool open() override;
    void close() override;
    bool isAttached() const override;
    std::string endpointDescription() const override;

    Usb3BulkStatus bulkInFrame(std::uint8_t* outBuf, std::size_t cap,
                               std::size_t& outLen, int timeoutMs) override;
    bool controlRoundTrip(std::string_view command, std::string& response) override;

    Usb3BulkStatus fetchDeepChunk(const Ch32FsdxHeader& req,
                                  Ch32FsdxHeader& respHdr,
                                  std::uint8_t* outPayload, std::size_t payloadCap) override;
    std::uint32_t referenceDeepCrc32(std::uint8_t channelMask, std::uint8_t sampleFormat,
                                     std::uint32_t totalPoints) const override;

    /* Fault-injection & hot-plug controls for automated verification */
    bool isVirtualSimulation() const override { return true; }
    bool setVirtualAttached(bool attached) override { setAttached(attached); return true; }
    void setAttached(bool attached);
    void injectDropNextFrame();
    void injectSeqJumpOnce(std::uint32_t jump = 3);
    void injectCrcCorruptNextFrame();
    void injectDeepChunkCrcCorruptOnce();
    void injectDeepDisconnectAtOffset(std::uint32_t pointOffset);

    Ch32BridgeStats bridgeStats() const;

    /* Deterministic sample generator used both by device chunk streaming and CRC verification */
    static std::int16_t deepSampleQ88(std::uint32_t pointIndex, std::uint8_t channel);

private:
    std::size_t buildV3WaveFrame(std::uint32_t seq, std::uint8_t* outBuf, std::size_t cap);

    int streamFps_ = 60;
    int streamDepth_ = 1024;
    bool crcEnabled_ = true;

    mutable std::mutex mutex_;
    bool open_ = false;
    std::atomic<bool> attached_{true};
    std::uint32_t nextSeq_ = 1;
    bool dropNext_ = false;
    std::uint32_t seqJumpPending_ = 0;
    bool corruptCrcNext_ = false;
    bool corruptDeepCrcOnce_ = false;
    std::uint32_t deepDisconnectOffset_ = 0;

    std::vector<std::uint8_t> bridgeRing_;
    Ch32Bridge bridge_{};
    RemoteScopeState remoteState_{};
};

/* Helper: run resumable FSDX deep memory export over any IUsb3BulkBackend.
 * Optional `outBinPath` / `outCsvPath` write verified samples to disk (CSV capped to maxCsvRows). */
DeepExportResult runResumableDeepExport(IUsb3BulkBackend& backend,
                                        const DeepExportRequest& req,
                                        DeepExportResult* resumeFrom = nullptr,
                                        const std::string& outBinPath = {},
                                        const std::string& outCsvPath = {},
                                        std::uint32_t maxCsvRows = 1024U,
                                        const std::atomic<bool>* cancelFlag = nullptr);

} // namespace freescope::pc_host
