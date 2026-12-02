#ifndef FREESCOPE_PL_ACCEL_PROBE_H
#define FREESCOPE_PL_ACCEL_PROBE_H
#include <stdint.h>
#define FSPL_MAGIC UINT32_C(0x4653504c)
#define FSPL_VERSION_MAJOR UINT32_C(1)
#define FSPL_FEATURE_RX   UINT32_C(1)
#define FSPL_FEATURE_TRIG UINT32_C(2)
#define FSPL_FEATURE_DMA  UINT32_C(4)
#define FSPL_FEATURE_DPO  UINT32_C(8)
#define FSPL_FEATURE_HIST UINT32_C(16)
typedef struct { volatile const uint32_t *registers; } fspl_probe_t;
/* Supply a mapped aperture that can be read safely on this platform.
 * Use a null aperture when the active hardware map has no PL endpoint.
 */
typedef enum { FSPL_ACCEL_NEON=0, FSPL_ACCEL_PL=1 } fspl_backend_t;
fspl_backend_t fspl_probe_backend(const fspl_probe_t *probe, uint32_t required_features);
#endif
