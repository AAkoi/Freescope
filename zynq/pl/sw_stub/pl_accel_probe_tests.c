#include "pl_accel_probe.h"
#include <assert.h>
int main(void)
{
    volatile uint32_t regs[3] = { FSPL_MAGIC, UINT32_C(0x00010000), UINT32_C(0x1f) };
    fspl_probe_t probe = { regs };
    assert(fspl_probe_backend(&probe, FSPL_FEATURE_DPO | FSPL_FEATURE_HIST) == FSPL_ACCEL_PL);
    regs[0] = 0;
    assert(fspl_probe_backend(&probe, FSPL_FEATURE_DPO) == FSPL_ACCEL_NEON);
    regs[0] = FSPL_MAGIC;
    regs[1] = UINT32_C(0x00020000);
    assert(fspl_probe_backend(&probe, FSPL_FEATURE_DPO) == FSPL_ACCEL_NEON);
    regs[1] = UINT32_C(0x00010001);
    regs[2] = FSPL_FEATURE_DMA;
    assert(fspl_probe_backend(&probe, FSPL_FEATURE_DPO) == FSPL_ACCEL_NEON);
    assert(fspl_probe_backend(&probe, FSPL_FEATURE_DMA) == FSPL_ACCEL_PL);
    assert(fspl_probe_backend(0, FSPL_FEATURE_DPO) == FSPL_ACCEL_NEON);
    probe.registers = 0;
    assert(fspl_probe_backend(&probe, FSPL_FEATURE_DMA) == FSPL_ACCEL_NEON);
    return 0;
}
