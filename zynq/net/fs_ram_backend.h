#ifndef FREESCOPE_FS_RAM_BACKEND_H
#define FREESCOPE_FS_RAM_BACKEND_H

#include "fs_backend_c.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FREESCOPE_RAM_FS_MAX_FILES 8u
#define FREESCOPE_RAM_FS_MAX_FILE_BYTES 32768u

typedef struct {
    uint8_t used;
    char name[256]; /* Canonical "int:/..." path */
    size_t size;
    uint8_t data[FREESCOPE_RAM_FS_MAX_FILE_BYTES];
} FreescopeRamFsSlot;

typedef struct {
    FreescopeRamFsSlot slots[FREESCOPE_RAM_FS_MAX_FILES];
    uint32_t next_seq;
} FreescopeRamFs;

/* Initializes a 100% volatile PS-RAM-only filesystem backend (zero Flash/SD I/O, zero heap). */
void freescope_ram_fs_init(FreescopeRamFs *fs);
FreescopeFsBackend freescope_ram_fs_make_backend(FreescopeRamFs *fs);

#ifdef __cplusplus
}
#endif

#endif /* FREESCOPE_FS_RAM_BACKEND_H */
