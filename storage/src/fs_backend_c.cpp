#include "fs_backend_c.h"
#include "storage_service.hpp"

#include <cstring>

namespace freescope::storage {
namespace {

int mapVfsStatus(VfsStatus st)
{
    switch(st) {
        case VfsStatus::Ok: return FREESCOPE_FS_OK;
        case VfsStatus::InvalidPath:
        case VfsStatus::NameTooLong: return FREESCOPE_FS_ERR_INVALID_PATH;
        case VfsStatus::NotFound: return FREESCOPE_FS_ERR_NOT_FOUND;
        case VfsStatus::AlreadyExists: return FREESCOPE_FS_ERR_EXISTS;
        case VfsStatus::NoSpace:
        case VfsStatus::QuotaExceeded: return FREESCOPE_FS_ERR_NO_SPACE;
        case VfsStatus::ReadOnly: return FREESCOPE_FS_ERR_READ_ONLY;
        case VfsStatus::Offline:
        case VfsStatus::SessionReset: return FREESCOPE_FS_ERR_OFFLINE;
        case VfsStatus::Busy:
        case VfsStatus::IoError:
        case VfsStatus::CrcError: return FREESCOPE_FS_ERR_IO;
    }
    return FREESCOPE_FS_ERR_IO;
}

int isSdOnlineCb(void* ctx)
{
    auto* st = static_cast<FsBackendAdapterState*>(ctx);
    return (st != nullptr && st->service != nullptr && st->service->isSdOnline()) ? 1 : 0;
}

int listPageCb(void* ctx, const char* path, uint32_t cursor,
               FreescopeFsEntry* entries, size_t maxEntries,
               size_t* outCount, uint32_t* outNextCursor, uint8_t* outEof)
{
    auto* st = static_cast<FsBackendAdapterState*>(ctx);
    if(st == nullptr || st->service == nullptr || entries == nullptr || maxEntries == 0U) {
        return FREESCOPE_FS_ERR_INVALID_PATH;
    }
    constexpr std::size_t kBatch = 16U;
    const std::size_t cap = maxEntries < kBatch ? maxEntries : kBatch;
    VfsDirEntry tmp[kBatch]{};
    std::size_t count = 0U;
    std::uint32_t nextCur = 0U;
    bool eof = true;
    const VfsStatus rc = st->service->listUnified(path, cursor, tmp, cap, count, nextCur, eof);
    if(rc != VfsStatus::Ok) return mapVfsStatus(rc);
    for(std::size_t i = 0U; i < count; ++i) {
        std::memcpy(entries[i].name, tmp[i].name, sizeof(entries[i].name));
        entries[i].name[sizeof(entries[i].name) - 1U] = '\0';
        entries[i].size = tmp[i].size;
        entries[i].is_dir = tmp[i].isDir ? 1U : 0U;
    }
    if(outCount != nullptr) *outCount = count;
    if(outNextCursor != nullptr) *outNextCursor = nextCur;
    if(outEof != nullptr) *outEof = eof ? 1U : 0U;
    return FREESCOPE_FS_OK;
}

int statFileCb(void* ctx, const char* path, uint64_t* outSize, uint8_t* outIsDir)
{
    auto* st = static_cast<FsBackendAdapterState*>(ctx);
    if(st == nullptr || st->service == nullptr) return FREESCOPE_FS_ERR_OFFLINE;
    VfsFileStat info{};
    const VfsStatus rc = st->service->stat(path, info);
    if(rc != VfsStatus::Ok) return mapVfsStatus(rc);
    if(outSize != nullptr) *outSize = info.size;
    if(outIsDir != nullptr) *outIsDir = info.isDir ? 1U : 0U;
    return FREESCOPE_FS_OK;
}

int readRangeCb(void* ctx, const char* path, uint64_t offset,
                uint8_t* outBuf, size_t maxLen, size_t* outLen)
{
    auto* st = static_cast<FsBackendAdapterState*>(ctx);
    if(st == nullptr || st->service == nullptr) return FREESCOPE_FS_ERR_OFFLINE;
    std::size_t got = 0U;
    const VfsStatus rc = st->service->readRange(path, offset, outBuf, maxLen, got);
    if(rc != VfsStatus::Ok) return mapVfsStatus(rc);
    if(outLen != nullptr) *outLen = got;
    return FREESCOPE_FS_OK;
}

int removeFileCb(void* ctx, const char* path)
{
    auto* st = static_cast<FsBackendAdapterState*>(ctx);
    if(st == nullptr || st->service == nullptr) return FREESCOPE_FS_ERR_OFFLINE;
    return mapVfsStatus(st->service->remove(path));
}

int renameFileCb(void* ctx, const char* srcPath, const char* dstPath)
{
    auto* st = static_cast<FsBackendAdapterState*>(ctx);
    if(st == nullptr || st->service == nullptr) return FREESCOPE_FS_ERR_OFFLINE;
    /* Try same-volume atomic rename first; fall back to cross-volume move if scratch is provided. */
    IVolume* srcVol = nullptr;
    IVolume* dstVol = nullptr;
    bool srcSd = false;
    bool dstSd = false;
    char srcRel[256]{};
    char dstRel[256]{};
    if(!st->service->vfs().resolve(srcPath, srcVol, srcSd, srcRel) ||
       !st->service->vfs().resolve(dstPath, dstVol, dstSd, dstRel)) {
        return FREESCOPE_FS_ERR_INVALID_PATH;
    }
    if(srcSd == dstSd) {
        return mapVfsStatus(st->service->vfs().rename(srcPath, dstPath));
    }
    if(st->moveScratch == nullptr || st->moveScratchCap == 0U) {
        return FREESCOPE_FS_ERR_NO_SPACE;
    }
    return mapVfsStatus(st->service->moveFile(srcPath, dstPath, st->moveScratch, st->moveScratchCap));
}

int triggerHcopyCb(void* ctx, char* outPath, size_t outCap)
{
    auto* st = static_cast<FsBackendAdapterState*>(ctx);
    if(st == nullptr || st->hcopyCb == nullptr) return FREESCOPE_FS_ERR_OFFLINE;
    return st->hcopyCb(st->hcopyCtx, outPath, outCap);
}

} // namespace

FreescopeFsBackend makeStorageFsBackend(FsBackendAdapterState* state)
{
    FreescopeFsBackend b{};
    b.ctx = state;
    b.is_sd_online = &isSdOnlineCb;
    b.list_page = &listPageCb;
    b.stat_file = &statFileCb;
    b.read_range = &readRangeCb;
    b.remove_file = &removeFileCb;
    b.rename_file = &renameFileCb;
    b.trigger_hcopy = &triggerHcopyCb;
    return b;
}

} // namespace freescope::storage
