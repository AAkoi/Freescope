#ifndef FREESCOPE_FS_SCPI_H
#define FREESCOPE_FS_SCPI_H

#include "fs_backend_c.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 1 if `line` is a standard MMEMory:* / HCOPy:* SCPI command (case-insensitive). */
int freescope_is_fs_scpi_command(const char *line);

/* Execute MMEMory:CATalog? / MMEMory:DATA? / MMEMory:DELete / MMEMory:MOVE / HCOPy:IMMediate
 * against `fs` (NULL or unbound backend returns "ERR STORAGE_OFFLINE\n").
 * Returns bytes written into `out` (excluding NUL). */
size_t freescope_fs_handle_scpi(const FreescopeFsBackend *fs, const char *line,
                                char *out, size_t out_cap);

/* Build JSON response for GET /fs/list?path=&cursor= into `out` (returns bytes written, 0 on overflow). */
size_t freescope_fs_format_list_json(const FreescopeFsBackend *fs, const char *path,
                                     uint32_t cursor, char *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* FREESCOPE_FS_SCPI_H */
