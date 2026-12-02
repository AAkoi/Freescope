#pragma once

#include "fsrpc_proto.h"
#include "remote_volume.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace freescope::storage {

/* PC-side simulated STM32 SD card FSRPC server backed by a local host folder.
 * Supports:
 *   - Sandboxed path resolution + default write restriction to `/Freescope` (read-only elsewhere)
 *   - Pagination for huge directories (>= 10,000 files)
 *   - Fault injection: timeout, CRC corruption, card remove/re-insert, BUSY(retry_after_ms), STM32 session reboot */
class FakeStm32SdServer {
public:
    explicit FakeStm32SdServer(std::filesystem::path rootDir,
                               std::uint32_t sessionId = 0x53440001U,
                               std::uint32_t maxChunkSize = 4096U);

    FsrpcTransport makeTransport();

    void setCardPresent(bool present) { cardPresent_ = present; }
    void setWriteProtected(bool wp) { writeProtected_ = wp; }
    void setWritablePrefix(std::string prefix) { writablePrefix_ = std::move(prefix); }
    void simulateReboot(std::uint32_t newSessionId);

    void injectTimeoutOnce() { injectTimeoutCount_ += 1; }
    void injectCrcCorruptOnce() { injectCrcCount_ += 1; }
    void injectBusyOnce(std::uint32_t retryAfterMs = 10U) {
        injectBusyCount_ += 1;
        busyRetryMs_ = retryAfterMs;
    }

    std::uint64_t lastSetTimeUnix() const { return lastSetTime_; }
    std::uint32_t sessionId() const { return sessionId_; }

private:
    static int exchangeCb(void* ctx, const std::uint8_t* txFrame, std::size_t txLen,
                          std::uint8_t* rxBuf, std::size_t rxCap, std::size_t* outRxLen);
    static void sleepCb(void* ctx, std::uint32_t ms);

    int handleFrame(const std::uint8_t* txFrame, std::size_t txLen,
                    std::uint8_t* rxBuf, std::size_t rxCap, std::size_t* outRxLen);
    bool resolveSafePath(const std::string& relPath, std::filesystem::path& outHostPath) const;
    bool isWritablePath(const std::string& relPath) const;

    struct OpenHandle {
        std::filesystem::path path;
        bool writable = false;
    };
    struct CachedDirItem {
        std::string name;
        std::uint64_t size = 0;
        bool isDir = false;
    };

    std::filesystem::path rootDir_;
    std::uint32_t sessionId_ = 1U;
    std::uint32_t maxChunkSize_ = 4096U;
    bool cardPresent_ = true;
    bool writeProtected_ = false;
    std::string writablePrefix_ = "/Freescope";
    std::uint64_t lastSetTime_ = 0U;

    int injectTimeoutCount_ = 0;
    int injectCrcCount_ = 0;
    int injectBusyCount_ = 0;
    std::uint32_t busyRetryMs_ = 10U;

    std::uint32_t nextHandle_ = 1U;
    std::map<std::uint32_t, OpenHandle> handles_;
    std::string cachedListPath_;
    std::vector<CachedDirItem> cachedListItems_;
};

} // namespace freescope::storage
