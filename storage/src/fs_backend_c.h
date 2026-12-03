#ifndef FREESCOPE_STORAGE_FS_BACKEND_C_H
#define FREESCOPE_STORAGE_FS_BACKEND_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FREESCOPE_FS_OK = 0,
    FREESCOPE_FS_ERR_INVALID_PATH = -1,
    FREESCOPE_FS_ERR_NOT_FOUND = -2,
    FREESCOPE_FS_ERR_EXISTS = -3,
    FREESCOPE_FS_ERR_NO_SPACE = -4,
    FREESCOPE_FS_ERR_READ_ONLY = -5,
    FREESCOPE_FS_ERR_OFFLINE = -6,
    FREESCOPE_FS_ERR_IO = -7
} FreescopeFsResult;

typedef struct {
    char name[256];
    uint64_t size;
    uint8_t is_dir;
} FreescopeFsEntry;

typedef struct {
    void *ctx;
    int (*is_sd_online)(void *ctx);
    int (*list_page)(void *ctx, const char *path, uint32_t cursor,
                     FreescopeFsEntry *entries, size_t max_entries,
                     size_t *out_count, uint32_t *out_next_cursor, uint8_t *out_eof);
    int (*stat_file)(void *ctx, const char *path, uint64_t *out_size, uint8_t *out_is_dir);
    int (*read_range)(void *ctx, const char *path, uint64_t offset,
                      uint8_t *out_buf, size_t max_len, size_t *out_len);
    int (*remove_file)(void *ctx, const char *path);
    int (*rename_file)(void *ctx, const char *src_path, const char *dst_path);
    int (*trigger_hcopy)(void *ctx, char *out_path, size_t out_cap);
} FreescopeFsBackend;

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
namespace freescope::storage {

class StorageService;

struct FsBackendAdapterState {
    StorageService* service = nullptr;
    uint8_t* moveScratch = nullptr;
    size_t moveScratchCap = 0U;
    int (*hcopyCb)(void* hcopyCtx, char* outPath, size_t outCap) = nullptr;
    void* hcopyCtx = nullptr;
};

FreescopeFsBackend makeStorageFsBackend(FsBackendAdapterState* state);

} // namespace freescope::storage
#endif

#endif /* FREESCOPE_STORAGE_FS_BACKEND_C_H */
