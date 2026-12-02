#pragma once

#include "fsrpc_proto.h"
#include "vfs.hpp"

#include <cstddef>
#include <cstdint>

namespace freescope::storage {

/* Transport callback exchanging one raw FSRPC frame with STM32 (SPI/I2C/fake_stm32_sd).
 * Returns 0 on transport success (with response written to rxBuf[0..outRxLen-1]),
 *         negative on link timeout / IO failure. */
struct FsrpcTransport {
    void* ctx = nullptr;
    int (*exchange)(void* ctx,
                    const std::uint8_t* txFrame, std::size_t txLen,
                    std::uint8_t* rxBuf, std::size_t rxCap, std::size_t* outRxLen) = nullptr;
    void (*sleepMs)(void* ctx, std::uint32_t ms) = nullptr;
};

/* Freestanding Zynq-side STM32 SD volume client over FSRPC (zero heap allocation).
 * Handles HELLO session tracking, CRC retry, BUSY(retry_after_ms) backoff, chunked read/write,
 * and automatic handle/session invalidation when STM32 resets or SD card is removed. */
class RemoteVolume final : public IVolume {
public:
    void init(FsrpcTransport transport, std::uint8_t* txBuf, std::size_t txCap,
              std::uint8_t* rxBuf, std::size_t rxCap);

    VfsStatus handshake();
    VfsStatus setTime(std::uint64_t unixSeconds);

    bool isOnline() const override { return online_; }
    std::uint32_t sessionId() const { return sessionId_; }
    std::uint32_t negotiatedChunkSize() const { return chunkSize_; }
    std::uint32_t crcRetries() const { return crcRetries_; }
    std::uint32_t busyRetries() const { return busyRetries_; }
    std::uint32_t sessionResets() const { return sessionResets_; }

    VfsStatus statFs(VfsStatFs& out) override;
    VfsStatus stat(const char* relPath, VfsFileStat& out) override;
    VfsStatus listDir(const char* relPath, std::uint32_t cursor,
                      VfsDirEntry* outEntries, std::size_t maxEntries,
                      std::size_t& outCount, std::uint32_t& outNextCursor, bool& outEof) override;
    VfsStatus mkdir(const char* relPath) override;
    VfsStatus writeAtomic(const char* relPath, const std::uint8_t* data, std::size_t len) override;
    VfsStatus readRange(const char* relPath, std::uint64_t offset,
                        std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen) override;
    VfsStatus rename(const char* oldRel, const char* newRel) override;
    VfsStatus remove(const char* relPath) override;

private:
    VfsStatus rpcCall(std::uint16_t cmd, const std::uint8_t* reqPl, std::size_t reqLen,
                      const std::uint8_t*& outRespPl, std::size_t& outRespLen,
                      bool allowSessionInit = false);
    static VfsStatus mapFsrpcErr(std::int32_t err);

    FsrpcTransport transport_{};
    std::uint8_t* txBuf_ = nullptr;
    std::size_t txCap_ = 0;
    std::uint8_t* rxBuf_ = nullptr;
    std::size_t rxCap_ = 0;
    std::uint32_t sessionId_ = 0;
    std::uint32_t chunkSize_ = FREESCOPE_FSRPC_DEFAULT_CHUNK;
    std::uint16_t nextSeq_ = 0;
    bool online_ = false;
    std::uint32_t crcRetries_ = 0;
    std::uint32_t busyRetries_ = 0;
    std::uint32_t sessionResets_ = 0;
};

} // namespace freescope::storage
