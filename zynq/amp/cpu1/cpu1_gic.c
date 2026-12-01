#include <stdint.h>

#define GICD 0xF8F01000u
#define GICC 0xF8F00100u
#define IRQ_GEM0 54u
#define MAX_IRQS 96u

typedef void (*FreescopeIrqHandler)(void *context);
typedef struct { FreescopeIrqHandler handler; void *context; } IrqEntry;
static IrqEntry handlers[MAX_IRQS];
static volatile uint32_t total_irqs;
static volatile uint32_t spurious_irqs;

static uint32_t read_reg(uint32_t address) { return *(volatile uint32_t *)address; }
static void write_reg(uint32_t address, uint32_t value) { *(volatile uint32_t *)address = value; }

void freescope_gic_disable_cpu_irqs(void) { __asm__ volatile("cpsid i\n\tdsb sy\n\tisb" ::: "memory"); }
void freescope_gic_enable_cpu_irqs(void) { __asm__ volatile("dsb sy\n\tisb\n\tcpsie i" ::: "memory"); }

void freescope_gic_init(void)
{
    freescope_gic_disable_cpu_irqs();
    for (uint32_t i = 0u; i < MAX_IRQS; ++i) { handlers[i].handler = 0; handlers[i].context = 0; }
    total_irqs = 0u;
    spurious_irqs = 0u;
    write_reg(GICD + 0x180u + 4u, 1u << (IRQ_GEM0 - 32u));
    write_reg(GICD + 0x280u + 4u, 1u << (IRQ_GEM0 - 32u));
    uint32_t target_address = GICD + 0x800u + (IRQ_GEM0 & ~3u);
    uint32_t shift = (IRQ_GEM0 % 4u) * 8u;
    uint32_t target = read_reg(target_address);
    target = (target & ~(0xffu << shift)) | (0x02u << shift);
    write_reg(target_address, target);
    write_reg(GICC + 4u, 0xffu);
    write_reg(GICC + 8u, 0u);
    write_reg(GICC, 1u);
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}

void freescope_gic_register(uint32_t irq, FreescopeIrqHandler handler, void *context,
                            uint8_t priority, uint8_t edge)
{
    if (irq >= MAX_IRQS) return;
    handlers[irq].handler = handler;
    handlers[irq].context = context;
    if (irq < 32u) return;
    uint32_t priority_address = GICD + 0x400u + irq;
    *(volatile uint8_t *)priority_address = priority;
    uint32_t config_address = GICD + 0xC00u + (irq / 16u) * 4u;
    uint32_t shift = (irq % 16u) * 2u;
    uint32_t config = read_reg(config_address) & ~(3u << shift);
    if (edge != 0u) config |= 2u << shift;
    write_reg(config_address, config);
}

void freescope_gic_enable_irq(uint32_t irq)
{
    if (irq >= MAX_IRQS) return;
    write_reg(GICD + 0x280u + (irq / 32u) * 4u, 1u << (irq % 32u));
    write_reg(GICD + 0x100u + (irq / 32u) * 4u, 1u << (irq % 32u));
    __asm__ volatile("dsb sy" ::: "memory");
}

void freescope_gic_disable_irq(uint32_t irq)
{
    if (irq >= MAX_IRQS) return;
    write_reg(GICD + 0x180u + (irq / 32u) * 4u, 1u << (irq % 32u));
    write_reg(GICD + 0x280u + (irq / 32u) * 4u, 1u << (irq % 32u));
    __asm__ volatile("dsb sy" ::: "memory");
}

void freescope_gic_disable(void)
{
    freescope_gic_disable_cpu_irqs();
    freescope_gic_disable_irq(IRQ_GEM0);
    write_reg(GICC, 0u);
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}

void freescope_gic_dispatch_irq(void)
{
    uint32_t iar = read_reg(GICC + 0x0Cu);
    uint32_t irq = iar & 0x3ffu;
    if (irq >= 1020u) { ++spurious_irqs; return; }
    ++total_irqs;
    if (irq < MAX_IRQS && handlers[irq].handler != 0) handlers[irq].handler(handlers[irq].context);
    write_reg(GICC + 0x10u, iar);
    __asm__ volatile("dsb sy" ::: "memory");
}

uint32_t freescope_gic_total_irqs(void) { return total_irqs; }
uint32_t freescope_gic_spurious_irqs(void) { return spurious_irqs; }
