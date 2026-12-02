#include "fake_stm32_sd.hpp"
#include "name_rules.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace freescope::storage {
namespace {

void wr16(std::uint8_t* p, std::uint16_t v)
{
    p[0] = static_cast<std::uint8_t>(v & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
}

void wr32(std::uint8_t* p, std::uint32_t v)
{
    p[0] = static_cast<std::uint8_t>(v & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
    p[3] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
}

void wr64(std::uint8_t* p, std::uint64_t v)
{
    wr32(p, static_cast<std::uint32_t>(v & 0xFFFFFFFFULL));
    wr32(p + 4U, static_cast<std::uint32_t>(v >> 32U));
}

std::uint16_t rd16(const std::uint8_t* p)
{
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) | (static_cast<std::uint16_t>(p[1]) << 8U));
}

std::uint32_t rd32(const std::uint8_t* p)
{
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) |
           (static_cast<std::uint32_t>(p[3]) << 24U);
}

std::uint64_t rd64(const std::uint8_t* p)
{
    return static_cast<std::uint64_t>(rd32(p)) | (static_cast<std::uint64_t>(rd32(p + 4U)) << 32U);
}

bool unpackString(const std::uint8_t* buf, std::size_t len, std::size_t& pos, std::string& out)
{
    if(pos + 2U > len) return false;
    const std::uint16_t n = rd16(buf + pos);
    pos += 2U;
    if(pos + n > len) return false;
    out.assign(reinterpret_cast<const char*>(buf + pos), n);
    pos += n;
    return true;
}

} // namespace

FakeStm32SdServer::FakeStm32SdServer(std::filesystem::path rootDir,
                                     std::uint32_t sessionId,
                                     std::uint32_t maxChunkSize)
    : rootDir_(std::move(rootDir))
    , sessionId_(sessionId != 0U ? sessionId : 1U)
    , maxChunkSize_(std::clamp<std::uint32_t>(maxChunkSize, 512U, FREESCOPE_FSRPC_MAX_CHUNK))
{
    std::error_code ec;
    std::filesystem::create_directories(rootDir_, ec);
}

FsrpcTransport FakeStm32SdServer::makeTransport()
{
    return FsrpcTransport{this, &FakeStm32SdServer::exchangeCb, &FakeStm32SdServer::sleepCb};
}

void FakeStm32SdServer::simulateReboot(std::uint32_t newSessionId)
{
    sessionId_ = (newSessionId != 0U && newSessionId != sessionId_) ? newSessionId : (sessionId_ + 1U);
    handles_.clear();
    cachedListPath_.clear();
    cachedListItems_.clear();
}

int FakeStm32SdServer::exchangeCb(void* ctx, const std::uint8_t* txFrame, std::size_t txLen,
                                  std::uint8_t* rxBuf, std::size_t rxCap, std::size_t* outRxLen)
{
    return static_cast<FakeStm32SdServer*>(ctx)->handleFrame(txFrame, txLen, rxBuf, rxCap, outRxLen);
}

void FakeStm32SdServer::sleepCb(void*, std::uint32_t)
{
    /* Fast deterministic host simulation (no wall-clock stall) */
}

bool FakeStm32SdServer::resolveSafePath(const std::string& relPath, std::filesystem::path& outHostPath) const
{
    if(!isValidVolumePath(relPath.c_str())) return false;
    std::error_code ec;
    const std::filesystem::path canonRoot = std::filesystem::weakly_canonical(rootDir_, ec);
    if(ec) return false;
    if(relPath == "/") {
        outHostPath = canonRoot;
        return true;
    }
    /* Strip leading '/' and reject symlinks at EVERY intermediate or leaf component! */
    std::filesystem::path p = canonRoot;
    std::size_t i = 1U;
    while(i < relPath.size()) {
        std::size_t slash = relPath.find('/', i);
        const std::string seg = (slash == std::string::npos)
                                    ? relPath.substr(i)
                                    : relPath.substr(i, slash - i);
        p /= std::filesystem::u8path(seg);
        const auto st = std::filesystem::symlink_status(p, ec);
        if(!ec && st.type() == std::filesystem::file_type::symlink) {
            return false; /* Block symlink traversal out of SD sandbox */
        }
        if(slash == std::string::npos) break;
        i = slash + 1U;
    }
    const std::filesystem::path canonTarget = std::filesystem::weakly_canonical(p, ec);
    if(ec) return false;
    /* Verify canonical target remains strictly inside canonRoot */
    auto rIt = canonRoot.begin();
    auto tIt = canonTarget.begin();
    for(; rIt != canonRoot.end(); ++rIt, ++tIt) {
        if(tIt == canonTarget.end() || *rIt != *tIt) {
            return false;
        }
    }
    outHostPath = canonTarget;
    return true;
}

bool FakeStm32SdServer::isWritablePath(const std::string& relPath) const
{
    if(writeProtected_) return false;
    if(writablePrefix_.empty() || writablePrefix_ == "/") return true;
    if(relPath == writablePrefix_) return true;
    if(relPath.size() > writablePrefix_.size() &&
       relPath.compare(0U, writablePrefix_.size(), writablePrefix_) == 0 &&
       relPath[writablePrefix_.size()] == '/') {
        return true;
    }
    return false;
}

int FakeStm32SdServer::handleFrame(const std::uint8_t* txFrame, std::size_t txLen,
                                   std::uint8_t* rxBuf, std::size_t rxCap, std::size_t* outRxLen)
{
    *outRxLen = 0U;
    if(injectTimeoutCount_ > 0) {
        --injectTimeoutCount_;
        return -1;
    }

    FreescopeLinkHeader rxHdr{};
    const std::uint8_t* reqPl = nullptr;
    if(fsrpc_decode_frame(txFrame, txLen, &rxHdr, &reqPl) != FSRPC_OK) {
        return -1;
    }

    FreescopeLinkHeader respHdr{};
    respHdr.magic = FREESCOPE_LINK_MAGIC;
    respHdr.version = FREESCOPE_LINK_VERSION;
    respHdr.channel = FREESCOPE_CH_FSRPC;
    respHdr.seq = rxHdr.seq;
    respHdr.cmd = rxHdr.cmd;
    respHdr.flags = FREESCOPE_LINK_FLAG_RESPONSE;
    respHdr.session_id = sessionId_;

    std::vector<std::uint8_t> respPl;
    auto sendErr = [&](std::int32_t err, std::uint32_t retryMs = 0U) -> int {
        respHdr.flags |= FREESCOPE_LINK_FLAG_ERROR;
        std::uint8_t epl[8]{};
        fsrpc_encode_error_payload(err, retryMs, epl);
        *outRxLen = fsrpc_encode_frame(&respHdr, epl, sizeof(epl), rxBuf, rxCap);
        return (*outRxLen > 0U) ? 0 : -1;
    };

    if(injectBusyCount_ > 0) {
        --injectBusyCount_;
        return sendErr(FSRPC_ERR_BUSY, busyRetryMs_);
    }

    if(rxHdr.cmd == FSRPC_CMD_HELLO) {
        respPl.resize(8U);
        wr32(respPl.data() + 0U, maxChunkSize_);
        wr32(respPl.data() + 4U, cardPresent_ ? 1U : 0U);
    }
    else {
        if(rxHdr.session_id != sessionId_) {
            return sendErr(FSRPC_ERR_SESSION);
        }
        if(!cardPresent_) {
            return sendErr(FSRPC_ERR_NO_CARD);
        }

        if(rxHdr.cmd == FSRPC_CMD_SETTIME) {
            if(reqPl == nullptr || rxHdr.payload_len < 8U) return sendErr(FSRPC_ERR_IO);
            lastSetTime_ = rd64(reqPl);
        }
        else if(rxHdr.cmd == FSRPC_CMD_STATFS) {
            respPl.resize(20U);
            wr64(respPl.data() + 0U, 32ULL * 1024ULL * 1024ULL * 1024ULL);
            wr64(respPl.data() + 8U, 24ULL * 1024ULL * 1024ULL * 1024ULL);
            wr32(respPl.data() + 16U, (cardPresent_ ? 1U : 0U) | (writeProtected_ ? 2U : 0U));
        }
        else if(rxHdr.cmd == FSRPC_CMD_STAT) {
            std::size_t pos = 0U;
            std::string rel;
            std::filesystem::path hp;
            if(!unpackString(reqPl, rxHdr.payload_len, pos, rel) || !resolveSafePath(rel, hp)) {
                return sendErr(FSRPC_ERR_INVALID_PATH);
            }
            std::error_code ec;
            if(!std::filesystem::exists(hp, ec)) return sendErr(FSRPC_ERR_NOT_FOUND);
            const bool isDir = std::filesystem::is_directory(hp, ec);
            const std::uint64_t sz = isDir ? 0ULL : std::filesystem::file_size(hp, ec);
            respPl.resize(20U);
            wr64(respPl.data() + 0U, sz);
            wr64(respPl.data() + 8U, lastSetTime_);
            wr32(respPl.data() + 16U, isDir ? 1U : 0U);
        }
        else if(rxHdr.cmd == FSRPC_CMD_LIST) {
            if(reqPl == nullptr || rxHdr.payload_len < 10U) return sendErr(FSRPC_ERR_INVALID_PATH);
            const std::uint32_t cursor = rd32(reqPl + 0U);
            const std::uint32_t maxItems = std::min<std::uint32_t>(rd32(reqPl + 4U), 64U);
            std::size_t pos = 8U;
            std::string rel;
            std::filesystem::path hp;
            if(!unpackString(reqPl, rxHdr.payload_len, pos, rel) || !resolveSafePath(rel, hp)) {
                return sendErr(FSRPC_ERR_INVALID_PATH);
            }
            std::error_code ec;
            if(!std::filesystem::is_directory(hp, ec)) return sendErr(FSRPC_ERR_NOT_FOUND);

            if(cursor == 0U || cachedListPath_ != rel) {
                cachedListItems_.clear();
                for(const auto& de : std::filesystem::directory_iterator(hp, ec)) {
                    CachedDirItem it{};
                    it.name = de.path().filename().u8string();
                    it.isDir = de.is_directory(ec);
                    it.size = it.isDir ? 0ULL : de.file_size(ec);
                    cachedListItems_.push_back(std::move(it));
                }
                std::sort(cachedListItems_.begin(), cachedListItems_.end(),
                          [](const CachedDirItem& a, const CachedDirItem& b) { return a.name < b.name; });
                cachedListPath_ = rel;
            }
            const auto& items = cachedListItems_;

            respPl.resize(12U);
            std::uint32_t written = 0U;
            std::uint32_t idx = cursor;
            while(idx < items.size() && written < maxItems) {
                const auto& it = items[idx];
                const std::size_t entryNeed = 22U + it.name.size();
                if(respPl.size() + entryNeed > maxChunkSize_) break;
                const std::size_t base = respPl.size();
                respPl.resize(base + entryNeed);
                wr64(respPl.data() + base + 0U, it.size);
                wr64(respPl.data() + base + 8U, lastSetTime_);
                wr32(respPl.data() + base + 16U, it.isDir ? 1U : 0U);
                wr16(respPl.data() + base + 20U, static_cast<std::uint16_t>(it.name.size()));
                std::memcpy(respPl.data() + base + 22U, it.name.data(), it.name.size());
                ++idx;
                ++written;
            }
            wr32(respPl.data() + 0U, idx);
            wr32(respPl.data() + 4U, written);
            wr32(respPl.data() + 8U, (idx >= items.size()) ? 1U : 0U);
        }
        else if(rxHdr.cmd == FSRPC_CMD_MKDIR) {
            std::size_t pos = 0U;
            std::string rel;
            std::filesystem::path hp;
            if(!unpackString(reqPl, rxHdr.payload_len, pos, rel) || !resolveSafePath(rel, hp)) {
                return sendErr(FSRPC_ERR_INVALID_PATH);
            }
            if(!isWritablePath(rel)) return sendErr(FSRPC_ERR_READ_ONLY);
            std::error_code ec;
            std::filesystem::create_directories(hp, ec);
            if(ec) return sendErr(FSRPC_ERR_IO);
            cachedListPath_.clear();
        }
        else if(rxHdr.cmd == FSRPC_CMD_OPEN) {
            if(reqPl == nullptr || rxHdr.payload_len < 6U) return sendErr(FSRPC_ERR_INVALID_PATH);
            const std::uint32_t mode = rd32(reqPl + 0U);
            std::size_t pos = 4U;
            std::string rel;
            std::filesystem::path hp;
            if(!unpackString(reqPl, rxHdr.payload_len, pos, rel) || !resolveSafePath(rel, hp)) {
                return sendErr(FSRPC_ERR_INVALID_PATH);
            }
            if(mode == 1U) {
                if(!isWritablePath(rel)) return sendErr(FSRPC_ERR_READ_ONLY);
                std::error_code ec;
                std::filesystem::create_directories(hp.parent_path(), ec);
                std::ofstream trunc(hp, std::ios::binary | std::ios::trunc);
                if(!trunc.is_open()) return sendErr(FSRPC_ERR_IO);
                cachedListPath_.clear();
            }
            else {
                std::error_code ec;
                if(!std::filesystem::is_regular_file(hp, ec)) return sendErr(FSRPC_ERR_NOT_FOUND);
            }
            const std::uint32_t hid = nextHandle_++;
            handles_[hid] = OpenHandle{hp, mode == 1U};
            respPl.resize(4U);
            wr32(respPl.data(), hid);
        }
        else if(rxHdr.cmd == FSRPC_CMD_WRITE) {
            if(reqPl == nullptr || rxHdr.payload_len < 16U) return sendErr(FSRPC_ERR_IO);
            const std::uint32_t hid = rd32(reqPl + 0U);
            const std::uint64_t off = rd64(reqPl + 4U);
            const std::uint32_t cnt = rd32(reqPl + 12U);
            auto it = handles_.find(hid);
            if(it == handles_.end() || !it->second.writable || 16U + cnt > rxHdr.payload_len) {
                return sendErr(FSRPC_ERR_BAD_HANDLE);
            }
            std::fstream fs(it->second.path, std::ios::binary | std::ios::in | std::ios::out);
            if(!fs.is_open()) return sendErr(FSRPC_ERR_IO);
            fs.seekp(static_cast<std::streamoff>(off));
            fs.write(reinterpret_cast<const char*>(reqPl + 16U), static_cast<std::streamsize>(cnt));
            if(!fs.good()) return sendErr(FSRPC_ERR_IO);
        }
        else if(rxHdr.cmd == FSRPC_CMD_READ) {
            if(reqPl == nullptr || rxHdr.payload_len < 16U) return sendErr(FSRPC_ERR_IO);
            const std::uint32_t hid = rd32(reqPl + 0U);
            const std::uint64_t off = rd64(reqPl + 4U);
            const std::uint32_t want = std::min<std::uint32_t>(rd32(reqPl + 12U), maxChunkSize_);
            auto it = handles_.find(hid);
            if(it == handles_.end()) return sendErr(FSRPC_ERR_BAD_HANDLE);
            std::ifstream ifs(it->second.path, std::ios::binary);
            if(!ifs.is_open()) return sendErr(FSRPC_ERR_IO);
            ifs.seekg(static_cast<std::streamoff>(off));
            respPl.resize(want);
            ifs.read(reinterpret_cast<char*>(respPl.data()), static_cast<std::streamsize>(want));
            respPl.resize(static_cast<std::size_t>(ifs.gcount()));
        }
        else if(rxHdr.cmd == FSRPC_CMD_CLOSE) {
            if(reqPl == nullptr || rxHdr.payload_len < 4U) return sendErr(FSRPC_ERR_BAD_HANDLE);
            handles_.erase(rd32(reqPl));
        }
        else if(rxHdr.cmd == FSRPC_CMD_RENAME) {
            std::size_t pos = 0U;
            std::string oldRel, newRel;
            std::filesystem::path hpOld, hpNew;
            if(!unpackString(reqPl, rxHdr.payload_len, pos, oldRel) ||
               !unpackString(reqPl, rxHdr.payload_len, pos, newRel) ||
               !resolveSafePath(oldRel, hpOld) || !resolveSafePath(newRel, hpNew)) {
                return sendErr(FSRPC_ERR_INVALID_PATH);
            }
            if(!isWritablePath(oldRel) || !isWritablePath(newRel)) return sendErr(FSRPC_ERR_READ_ONLY);
            std::error_code ec;
            std::filesystem::rename(hpOld, hpNew, ec);
            if(ec) return sendErr(FSRPC_ERR_IO);
            cachedListPath_.clear();
        }
        else if(rxHdr.cmd == FSRPC_CMD_REMOVE) {
            std::size_t pos = 0U;
            std::string rel;
            std::filesystem::path hp;
            if(!unpackString(reqPl, rxHdr.payload_len, pos, rel) || !resolveSafePath(rel, hp)) {
                return sendErr(FSRPC_ERR_INVALID_PATH);
            }
            if(!isWritablePath(rel)) return sendErr(FSRPC_ERR_READ_ONLY);
            std::error_code ec;
            if(!std::filesystem::remove(hp, ec)) return sendErr(FSRPC_ERR_NOT_FOUND);
            cachedListPath_.clear();
        }
        else {
            return sendErr(FSRPC_ERR_IO);
        }
    }

    *outRxLen = fsrpc_encode_frame(&respHdr, respPl.empty() ? nullptr : respPl.data(),
                                   respPl.size(), rxBuf, rxCap);
    if(*outRxLen == 0U) return -1;
    if(injectCrcCount_ > 0) {
        --injectCrcCount_;
        rxBuf[*outRxLen - 1U] ^= 0x55U;
    }
    return 0;
}

} // namespace freescope::storage
