#include "pl_accel_probe.h"

fspl_backend_t fspl_probe_backend(const fspl_probe_t *probe, uint32_t required_features)
{
    uint32_t features;
    if (probe == 0 || probe->registers == 0) return FSPL_ACCEL_NEON;
    if (probe->registers[0] != FSPL_MAGIC) return FSPL_ACCEL_NEON;
    if ((probe->registers[1] >> 16) != FSPL_VERSION_MAJOR) return FSPL_ACCEL_NEON;
    features = probe->registers[2];
    if ((features & required_features) != required_features)
        return FSPL_ACCEL_NEON;
    return FSPL_ACCEL_PL;
}
