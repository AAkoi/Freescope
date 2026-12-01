#include "gic.h"

#include <stddef.h>

#define GICD_BASE 0xF8F01000u
#define GICD_CTLR (GICD_BASE + 0x000u)
#define GICD_TYPER (GICD_BASE + 0x004u)
#define GICD_ISENABLER(n) (GICD_BASE + 0x100u + 4u * (n))
#define GICD_ICENABLER(n) (GICD_BASE + 0x180u + 4u * (n))
#define GICD_ICPENDR(n) (GICD_BASE + 0x280u + 4u * (n))
#define GICD_IPRIORITYR(n) (GICD_BASE + 0x400u + 4u * (n))
#define GICD_ITARGETSR(n) (GICD_BASE + 0x800u + 4u * (n))
#define GICD_ICFGR(n) (GICD_BASE + 0xC00u + 4u * (n))

#define GICC_BASE 0xF8F00100u
#define GICC_CTLR (GICC_BASE + 0x000u)
#define GICC_PMR (GICC_BASE + 0x004u)
#define GICC_BPR (GICC_BASE + 0x008u)
#define GICC_IAR (GICC_BASE + 0x00Cu)
#define GICC_EOIR (GICC_BASE + 0x010u)

#define MAX_GIC_IRQS 96u

typedef struct {
    FreescopeIrqHandler handler;
    void *context;
} IrqEntry;

static IrqEntry g_irq_table[MAX_GIC_IRQS];
static volatile uint32_t g_total_irqs = 0u;
static volatile uint32_t g_spurious_irqs = 0u;

static inline uint32_t reg_read(uint32_t addr)
{
    return *(volatile uint32_t *)addr;
}

static inline void reg_write(uint32_t addr, uint32_t val)
{
    *(volatile uint32_t *)addr = val;
}

void freescope_gic_disable_cpu_irqs(void)
{
    __asm__ volatile("cpsid i\n\tdsb sy\n\tisb" ::: "memory");
}

void freescope_gic_enable_cpu_irqs(void)
{
    __asm__ volatile("dsb sy\n\tisb\n\tcpsie i" ::: "memory");
}

void freescope_gic_init(void)
{
    freescope_gic_disable_cpu_irqs();
    g_total_irqs = 0u;
    g_spurious_irqs = 0u;
    for (uint32_t i = 0u; i < MAX_GIC_IRQS; ++i) {
        g_irq_table[i].handler = NULL;
        g_irq_table[i].context = NULL;
    }

    reg_write(GICC_CTLR, 0u);
    reg_write(GICD_CTLR, 0u);

    uint32_t lines = ((reg_read(GICD_TYPER) & 0x1Fu) + 1u) * 32u;
    if (lines > MAX_GIC_IRQS) {
        lines = MAX_GIC_IRQS;
    }
    uint32_t regs = lines / 32u;
    for (uint32_t i = 0u; i < regs; ++i) {
        reg_write(GICD_ICENABLER(i), 0xFFFFFFFFu);
        reg_write(GICD_ICPENDR(i), 0xFFFFFFFFu);
    }

    /* Default all SPIs (ID >= 32) to priority 0xA0 and target CPU0. */
    for (uint32_t i = 8u; i < lines / 4u; ++i) {
        reg_write(GICD_IPRIORITYR(i), 0xA0A0A0A0u);
        reg_write(GICD_ITARGETSR(i), 0x01010101u);
    }
    for (uint32_t i = 2u; i < lines / 16u; ++i) {
        reg_write(GICD_ICFGR(i), 0u);
    }

    reg_write(GICC_PMR, 0xF0u);
    reg_write(GICC_BPR, 0x00u);
    reg_write(GICC_CTLR, 0x07u);
    reg_write(GICD_CTLR, 0x01u);
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}

void freescope_gic_register(uint32_t irq_id, FreescopeIrqHandler handler, void *context,
                            uint8_t priority, uint8_t edge_triggered)
{
    if (irq_id >= MAX_GIC_IRQS) {
        return;
    }
    g_irq_table[irq_id].handler = handler;
    g_irq_table[irq_id].context = context;

    if (irq_id >= 32u) {
        uint32_t prio_reg = irq_id / 4u;
        uint32_t prio_shift = (irq_id % 4u) * 8u;
        uint32_t val = reg_read(GICD_IPRIORITYR(prio_reg));
        val = (val & ~(0xFFu << prio_shift)) | ((uint32_t)priority << prio_shift);
        reg_write(GICD_IPRIORITYR(prio_reg), val);

        uint32_t tgt_reg = irq_id / 4u;
        uint32_t tgt_shift = (irq_id % 4u) * 8u;
        uint32_t tgt = reg_read(GICD_ITARGETSR(tgt_reg));
        tgt = (tgt & ~(0xFFu << tgt_shift)) | (0x01u << tgt_shift);
        reg_write(GICD_ITARGETSR(tgt_reg), tgt);

        uint32_t cfg_reg = irq_id / 16u;
        uint32_t cfg_shift = (irq_id % 16u) * 2u;
        uint32_t cfg = reg_read(GICD_ICFGR(cfg_reg));
        cfg &= ~(0x3u << cfg_shift);
        if (edge_triggered != 0u) {
            cfg |= (0x2u << cfg_shift);
        }
        reg_write(GICD_ICFGR(cfg_reg), cfg);
    }
}

void freescope_gic_enable_irq(uint32_t irq_id)
{
    if (irq_id >= MAX_GIC_IRQS) {
        return;
    }
    reg_write(GICD_ICPENDR(irq_id / 32u), 1u << (irq_id % 32u));
    reg_write(GICD_ISENABLER(irq_id / 32u), 1u << (irq_id % 32u));
    __asm__ volatile("dsb sy" ::: "memory");
}

void freescope_gic_disable_irq(uint32_t irq_id)
{
    if (irq_id >= MAX_GIC_IRQS) {
        return;
    }
    reg_write(GICD_ICENABLER(irq_id / 32u), 1u << (irq_id % 32u));
    reg_write(GICD_ICPENDR(irq_id / 32u), 1u << (irq_id % 32u));
    __asm__ volatile("dsb sy" ::: "memory");
}

void freescope_gic_disable(void)
{
    freescope_gic_disable_cpu_irqs();
    reg_write(GICC_CTLR, 0u);
    reg_write(GICD_CTLR, 0u);
    for (uint32_t i = 0u; i < MAX_GIC_IRQS / 32u; ++i) {
        reg_write(GICD_ICENABLER(i), 0xFFFFFFFFu);
        reg_write(GICD_ICPENDR(i), 0xFFFFFFFFu);
    }
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}

void freescope_gic_dispatch_irq(void)
{
    uint32_t iar = reg_read(GICC_IAR);
    uint32_t irq_id = iar & 0x3FFu;
    if (irq_id >= 1020u) {
        ++g_spurious_irqs;
        return;
    }
    ++g_total_irqs;
    if (irq_id < MAX_GIC_IRQS && g_irq_table[irq_id].handler != NULL) {
        g_irq_table[irq_id].handler(g_irq_table[irq_id].context);
    }
    reg_write(GICC_EOIR, iar);
    __asm__ volatile("dsb sy" ::: "memory");
}

uint32_t freescope_gic_total_irqs(void)
{
    return g_total_irqs;
}

uint32_t freescope_gic_spurious_irqs(void)
{
    return g_spurious_irqs;
}
