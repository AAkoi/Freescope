#include "remote_volume.hpp"

#include <cstring>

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

bool packString(std::uint8_t* dst, std::size_t cap, std::size_t& pos, const char* s)
{
    const std::size_t n = std::strlen(s);
    if(n > 65535U || pos + 2U + n > cap) return false;
    wr16(dst + pos, static_cast<std::uint16_t>(n));
    pos += 2U;
    if(n > 0U) std::memcpy(dst + pos, s, n);
    pos += n;
    return true;
}

} // namespace

void RemoteVolume::init(FsrpcTransport transport, std::uint8_t* txBuf, std::size_t txCap,
                        std::uint8_t* rxBuf, std::size_t rxCap)
{
    transport_ = transport;
    txBuf_ = txBuf;
    txCap_ = txCap;
    rxBuf_ = rxBuf;
    rxCap_ = rxCap;
    sessionId_ = 0U;
    chunkSize_ = FREESCOPE_FSRPC_DEFAULT_CHUNK;
    nextSeq_ = 0U;
    online_ = false;
    crcRetries_ = 0U;
    busyRetries_ = 0U;
    sessionResets_ = 0U;
}

VfsStatus RemoteVolume::mapFsrpcErr(std::int32_t err)
{
    switch(err) {
        case FSRPC_OK: return VfsStatus::Ok;
        case FSRPC_ERR_NO_CARD: return VfsStatus::Offline;
        case FSRPC_ERR_NOT_FOUND: return VfsStatus::NotFound;
        case FSRPC_ERR_EXISTS: return VfsStatus::AlreadyExists;
        case FSRPC_ERR_NO_SPACE: return VfsStatus::NoSpace;
        case FSRPC_ERR_READ_ONLY: return VfsStatus::ReadOnly;
        case FSRPC_ERR_INVALID_PATH: return VfsStatus::InvalidPath;
        case FSRPC_ERR_SESSION: return VfsStatus::SessionReset;
        case FSRPC_ERR_BUSY: return VfsStatus::Busy;
        case FSRPC_ERR_CRC: return VfsStatus::CrcError;
        default: return VfsStatus::IoError;
    }
}

VfsStatus RemoteVolume::rpcCall(std::uint16_t cmd, const std::uint8_t* reqPl, std::size_t reqLen,
                                const std::uint8_t*& outRespPl, std::size_t& outRespLen,
                                bool allowSessionInit)
{
    outRespPl = nullptr;
    outRespLen = 0U;
    if(transport_.exchange == nullptr || txBuf_ == nullptr || rxBuf_ == nullptr) return VfsStatus::Offline;
    if(!allowSessionInit && !online_) return VfsStatus::Offline;

    const std::uint16_t seq = ++nextSeq_;
    FreescopeLinkHeader txHdr{};
    txHdr.magic = FREESCOPE_LINK_MAGIC;
    txHdr.version = FREESCOPE_LINK_VERSION;
    txHdr.channel = FREESCOPE_CH_FSRPC;
    txHdr.seq = seq;
    txHdr.cmd = cmd;
    txHdr.flags = 0U;
    txHdr.session_id = sessionId_;

    const std::size_t txLen = fsrpc_encode_frame(&txHdr, reqPl, reqLen, txBuf_, txCap_);
    if(txLen == 0U) return VfsStatus::IoError;

    for(int attempt = 0; attempt < 4; ++attempt) {
        std::size_t rxLen = 0U;
        const int xrc = transport_.exchange(transport_.ctx, txBuf_, txLen, rxBuf_, rxCap_, &rxLen);
        if(xrc != 0) {
            if(attempt == 3) return VfsStatus::IoError;
            continue;
        }
        FreescopeLinkHeader rxHdr{};
        const std::uint8_t* rxPl = nullptr;
        const int drc = fsrpc_decode_frame(rxBuf_, rxLen, &rxHdr, &rxPl);
        if(drc != FSRPC_OK) {
            ++crcRetries_;
            if(attempt == 3) return VfsStatus::CrcError;
            continue;
        }
        if(rxHdr.channel != FREESCOPE_CH_FSRPC ||
           (rxHdr.flags & FREESCOPE_LINK_FLAG_RESPONSE) == 0U ||
           rxHdr.seq != seq || rxHdr.cmd != cmd) {
            ++crcRetries_;
            continue;
        }

        /* Detect STM32 reboot / session change: invalidate handles & mark offline! */
        if(!allowSessionInit && sessionId_ != 0U && rxHdr.session_id != sessionId_) {
            online_ = false;
            ++sessionResets_;
            return VfsStatus::SessionReset;
        }
        if(allowSessionInit) {
            sessionId_ = rxHdr.session_id;
        }

        if((rxHdr.flags & FREESCOPE_LINK_FLAG_ERROR) != 0U) {
            std::int32_t errCode = FSRPC_ERR_IO;
            std::uint32_t retryAfterMs = 0U;
            if(rxPl != nullptr && rxHdr.payload_len >= 8U) {
                (void)fsrpc_decode_error_payload(rxPl, rxHdr.payload_len, &errCode, &retryAfterMs);
            }
            if(errCode == FSRPC_ERR_BUSY && attempt < 3) {
                ++busyRetries_;
                if(transport_.sleepMs != nullptr && retryAfterMs > 0U) {
                    transport_.sleepMs(transport_.ctx, retryAfterMs);
                }
                continue;
            }
            if(errCode == FSRPC_ERR_NO_CARD) {
                online_ = false;
            }
            if(errCode == FSRPC_ERR_SESSION) {
                online_ = false;
                ++sessionResets_;
            }
            return mapFsrpcErr(errCode);
        }

        outRespPl = rxPl;
        outRespLen = rxHdr.payload_len;
        return VfsStatus::Ok;
    }
    return VfsStatus::IoError;
}

VfsStatus RemoteVolume::handshake()
{
    std::uint8_t req[8]{};
    wr32(req + 0U, FREESCOPE_LINK_VERSION);
    wr32(req + 4U, FREESCOPE_FSRPC_MAX_CHUNK);
    const std::uint8_t* resp = nullptr;
    std::size_t respLen = 0U;
    const VfsStatus rc = rpcCall(FSRPC_CMD_HELLO, req, sizeof(req), resp, respLen, true);
    if(rc != VfsStatus::Ok || resp == nullptr || respLen < 8U) {
        online_ = false;
        return (rc == VfsStatus::Ok) ? VfsStatus::IoError : rc;
    }
    const std::uint32_t srvChunk = rd32(resp + 0U);
    const std::uint32_t cardPresent = rd32(resp + 4U);
    chunkSize_ = (srvChunk >= 512U && srvChunk <= FREESCOPE_FSRPC_MAX_CHUNK)
                     ? srvChunk
                     : FREESCOPE_FSRPC_DEFAULT_CHUNK;
    online_ = (cardPresent != 0U);
    return online_ ? VfsStatus::Ok : VfsStatus::Offline;
}

VfsStatus RemoteVolume::setTime(std::uint64_t unixSeconds)
{
    std::uint8_t req[8]{};
    wr64(req, unixSeconds);
    const std::uint8_t* resp = nullptr;
    std::size_t respLen = 0U;
    return rpcCall(FSRPC_CMD_SETTIME, req, sizeof(req), resp, respLen);
}

VfsStatus RemoteVolume::statFs(VfsStatFs& out)
{
    out = {};
    const std::uint8_t* resp = nullptr;
    std::size_t respLen = 0U;
    const VfsStatus rc = rpcCall(FSRPC_CMD_STATFS, nullptr, 0U, resp, respLen);
    if(rc != VfsStatus::Ok || resp == nullptr || respLen < 20U) return (rc == VfsStatus::Ok) ? VfsStatus::IoError : rc;
    out.totalBytes = rd64(resp + 0U);
    out.freeBytes = rd64(resp + 8U);
    const std::uint32_t flags = rd32(resp + 16U);
    out.online = (flags & 1U) != 0U;
    out.readOnly = (flags & 2U) != 0U;
    online_ = out.online;
    return out.online ? VfsStatus::Ok : VfsStatus::Offline;
}

VfsStatus RemoteVolume::stat(const char* relPath, VfsFileStat& out)
{
    out = {};
    if(!isValidVolumePath(relPath)) return VfsStatus::InvalidPath;
    std::uint8_t req[280]{};
    std::size_t pos = 0U;
    if(!packString(req, sizeof(req), pos, relPath)) return VfsStatus::NameTooLong;
    const std::uint8_t* resp = nullptr;
    std::size_t respLen = 0U;
    const VfsStatus rc = rpcCall(FSRPC_CMD_STAT, req, pos, resp, respLen);
    if(rc != VfsStatus::Ok || resp == nullptr || respLen < 20U) return (rc == VfsStatus::Ok) ? VfsStatus::IoError : rc;
    out.size = rd64(resp + 0U);
    out.mtimeUnix = rd64(resp + 8U);
    out.isDir = (rd32(resp + 16U) & 1U) != 0U;
    return VfsStatus::Ok;
}

VfsStatus RemoteVolume::listDir(const char* relPath, std::uint32_t cursor,
                                VfsDirEntry* outEntries, std::size_t maxEntries,
                                std::size_t& outCount, std::uint32_t& outNextCursor, bool& outEof)
{
    outCount = 0U;
    outNextCursor = cursor;
    outEof = true;
    if(!isValidVolumePath(relPath) || outEntries == nullptr || maxEntries == 0U) return VfsStatus::InvalidPath;

    std::uint8_t req[300]{};
    std::size_t pos = 0U;
    wr32(req + pos, cursor); pos += 4U;
    wr32(req + pos, static_cast<std::uint32_t>(maxEntries)); pos += 4U;
    if(!packString(req, sizeof(req), pos, relPath)) return VfsStatus::NameTooLong;

    const std::uint8_t* resp = nullptr;
    std::size_t respLen = 0U;
    const VfsStatus rc = rpcCall(FSRPC_CMD_LIST, req, pos, resp, respLen);
    if(rc != VfsStatus::Ok || resp == nullptr || respLen < 12U) return (rc == VfsStatus::Ok) ? VfsStatus::IoError : rc;

    outNextCursor = rd32(resp + 0U);
    const std::uint32_t count = rd32(resp + 4U);
    outEof = (rd32(resp + 8U) != 0U);
    std::size_t p = 12U;
    for(std::uint32_t i = 0; i < count && outCount < maxEntries; ++i) {
        if(p + 22U > respLen) break;
        const std::uint64_t sz = rd64(resp + p); p += 8U;
        const std::uint64_t mt = rd64(resp + p); p += 8U;
        const std::uint32_t flags = rd32(resp + p); p += 4U;
        const std::uint16_t nlen = rd16(resp + p); p += 2U;
        if(p + nlen > respLen || nlen >= sizeof(outEntries[outCount].name)) break;
        std::memcpy(outEntries[outCount].name, resp + p, nlen);
        outEntries[outCount].name[nlen] = '\0';
        outEntries[outCount].size = sz;
        outEntries[outCount].mtimeUnix = mt;
        outEntries[outCount].isDir = (flags & 1U) != 0U;
        p += nlen;
        ++outCount;
    }
    return VfsStatus::Ok;
}

VfsStatus RemoteVolume::mkdir(const char* relPath)
{
    if(!isValidVolumePath(relPath)) return VfsStatus::InvalidPath;
    std::uint8_t req[280]{};
    std::size_t pos = 0U;
    if(!packString(req, sizeof(req), pos, relPath)) return VfsStatus::NameTooLong;
    const std::uint8_t* resp = nullptr;
    std::size_t respLen = 0U;
    return rpcCall(FSRPC_CMD_MKDIR, req, pos, resp, respLen);
}

VfsStatus RemoteVolume::writeAtomic(const char* relPath, const std::uint8_t* data, std::size_t len)
{
    if(!isValidVolumePath(relPath) || (len > 0U && data == nullptr)) return VfsStatus::InvalidPath;
    const std::size_t plen = std::strlen(relPath);
    if(plen + 4U >= 256U) return VfsStatus::NameTooLong;
    if(plen >= 4U && std::strcmp(relPath + plen - 4U, ".tmp") == 0) return VfsStatus::InvalidPath;

    char tmpPath[260]{};
    std::memcpy(tmpPath, relPath, plen);
    std::memcpy(tmpPath + plen, ".tmp", 5U);

    /* 1. OPEN(tmpPath, mode=WRITE_CREATE_TRUNC) */
    std::uint8_t openReq[290]{};
    std::size_t pos = 0U;
    wr32(openReq + pos, 1U); pos += 4U; /* mode=1: write/create/trunc */
    if(!packString(openReq, sizeof(openReq), pos, tmpPath)) return VfsStatus::NameTooLong;
    const std::uint8_t* resp = nullptr;
    std::size_t respLen = 0U;
    VfsStatus rc = rpcCall(FSRPC_CMD_OPEN, openReq, pos, resp, respLen);
    if(rc != VfsStatus::Ok || resp == nullptr || respLen < 4U) return (rc == VfsStatus::Ok) ? VfsStatus::IoError : rc;
    const std::uint32_t handle = rd32(resp);

    /* 2. WRITE in negotiated chunks (using caller-bounded static buffer; max chunkSize <= 32 KiB) */
    std::size_t off = 0U;
    const std::size_t maxPl = (txCap_ > FREESCOPE_LINK_HDR_BYTES + 16U)
                                  ? (txCap_ - FREESCOPE_LINK_HDR_BYTES - 16U)
                                  : 0U;
    const std::size_t step = (chunkSize_ < maxPl) ? chunkSize_ : maxPl;
    if(step == 0U) return VfsStatus::IoError;

    /* Use tail of rxBuf_? No, keep a fixed 4096+16 staging chunk on stack or write in 4096 B steps */
    std::uint8_t wbuf[4096U + 16U]{};
    const std::size_t safeStep = (step < 4096U) ? step : 4096U;
    while(off < len) {
        const std::size_t take = ((len - off) < safeStep) ? (len - off) : safeStep;
        wr32(wbuf + 0U, handle);
        wr64(wbuf + 4U, static_cast<std::uint64_t>(off));
        wr32(wbuf + 12U, static_cast<std::uint32_t>(take));
        std::memcpy(wbuf + 16U, data + off, take);
        rc = rpcCall(FSRPC_CMD_WRITE, wbuf, 16U + take, resp, respLen);
        if(rc != VfsStatus::Ok) {
            std::uint8_t cl[4]{};
            wr32(cl, handle);
            (void)rpcCall(FSRPC_CMD_CLOSE, cl, 4U, resp, respLen);
            (void)remove(tmpPath);
            return rc;
        }
        off += take;
    }

    /* 3. CLOSE(handle) */
    {
        std::uint8_t cl[4]{};
        wr32(cl, handle);
        rc = rpcCall(FSRPC_CMD_CLOSE, cl, 4U, resp, respLen);
        if(rc != VfsStatus::Ok) {
            (void)remove(tmpPath);
            return rc;
        }
    }

    /* 4. Atomic RENAME(tmpPath -> relPath) */
    rc = rename(tmpPath, relPath);
    if(rc != VfsStatus::Ok) {
        (void)remove(tmpPath);
        return rc;
    }
    return VfsStatus::Ok;
}

VfsStatus RemoteVolume::readRange(const char* relPath, std::uint64_t offset,
                                  std::uint8_t* outBuf, std::size_t maxLen, std::size_t& outLen)
{
    outLen = 0U;
    if(!isValidVolumePath(relPath) || (maxLen > 0U && outBuf == nullptr)) return VfsStatus::InvalidPath;
    if(maxLen == 0U) return VfsStatus::Ok;

    std::uint8_t openReq[290]{};
    std::size_t pos = 0U;
    wr32(openReq + pos, 0U); pos += 4U; /* mode=0: read */
    if(!packString(openReq, sizeof(openReq), pos, relPath)) return VfsStatus::NameTooLong;
    const std::uint8_t* resp = nullptr;
    std::size_t respLen = 0U;
    VfsStatus rc = rpcCall(FSRPC_CMD_OPEN, openReq, pos, resp, respLen);
    if(rc != VfsStatus::Ok || resp == nullptr || respLen < 4U) return (rc == VfsStatus::Ok) ? VfsStatus::IoError : rc;
    const std::uint32_t handle = rd32(resp);

    std::uint64_t curOff = offset;
    while(outLen < maxLen) {
        const std::size_t want = ((maxLen - outLen) < chunkSize_) ? (maxLen - outLen) : chunkSize_;
        std::uint8_t rreq[16]{};
        wr32(rreq + 0U, handle);
        wr64(rreq + 4U, curOff);
        wr32(rreq + 12U, static_cast<std::uint32_t>(want));
        rc = rpcCall(FSRPC_CMD_READ, rreq, sizeof(rreq), resp, respLen);
        if(rc != VfsStatus::Ok) {
            std::uint8_t cl[4]{};
            wr32(cl, handle);
            (void)rpcCall(FSRPC_CMD_CLOSE, cl, 4U, resp, respLen);
            return rc;
        }
        if(respLen == 0U || resp == nullptr) break;
        const std::size_t take = (respLen <= (maxLen - outLen)) ? respLen : (maxLen - outLen);
        std::memcpy(outBuf + outLen, resp, take);
        outLen += take;
        curOff += take;
        if(take < want) break; /* EOF */
    }

    std::uint8_t cl[4]{};
    wr32(cl, handle);
    (void)rpcCall(FSRPC_CMD_CLOSE, cl, 4U, resp, respLen);
    return VfsStatus::Ok;
}

VfsStatus RemoteVolume::rename(const char* oldRel, const char* newRel)
{
    if(!isValidVolumePath(oldRel) || !isValidVolumePath(newRel)) return VfsStatus::InvalidPath;
    std::uint8_t req[560]{};
    std::size_t pos = 0U;
    if(!packString(req, sizeof(req), pos, oldRel) || !packString(req, sizeof(req), pos, newRel)) {
        return VfsStatus::NameTooLong;
    }
    const std::uint8_t* resp = nullptr;
    std::size_t respLen = 0U;
    return rpcCall(FSRPC_CMD_RENAME, req, pos, resp, respLen);
}

VfsStatus RemoteVolume::remove(const char* relPath)
{
    if(!isValidVolumePath(relPath)) return VfsStatus::InvalidPath;
    std::uint8_t req[280]{};
    std::size_t pos = 0U;
    if(!packString(req, sizeof(req), pos, relPath)) return VfsStatus::NameTooLong;
    const std::uint8_t* resp = nullptr;
    std::size_t respLen = 0U;
    return rpcCall(FSRPC_CMD_REMOVE, req, pos, resp, respLen);
}

} // namespace freescope::storage
