#ifndef FREESCOPE_GIC_H
#define FREESCOPE_GIC_H

#include <stdint.h>

typedef void (*FreescopeIrqHandler)(void *context);

void freescope_gic_init(void);
void freescope_gic_register(uint32_t irq_id, FreescopeIrqHandler handler, void *context,
                            uint8_t priority, uint8_t edge_triggered);
void freescope_gic_enable_irq(uint32_t irq_id);
void freescope_gic_disable_irq(uint32_t irq_id);
void freescope_gic_enable_cpu_irqs(void);
void freescope_gic_disable_cpu_irqs(void);
void freescope_gic_disable(void);
void freescope_gic_dispatch_irq(void);
uint32_t freescope_gic_total_irqs(void);
uint32_t freescope_gic_spurious_irqs(void);

#endif
