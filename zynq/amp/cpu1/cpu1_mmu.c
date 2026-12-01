#include <stdint.h>

#define SECTION_COUNT 4096u
#define DEVICE_SHAREABLE 0x00000C06u
#define NORMAL_NON_CACHEABLE 0x00011C12u
#define NORMAL_WB_WA 0x00015DE6u
#define STRONGLY_ORDERED 0x00000C02u
#define OCM_HIGH 0x00004C0Eu

static uint32_t cpu1_section_table[SECTION_COUNT] __attribute__((aligned(16384)));

static void cpu1_maintain_l1_dcache(uint32_t clean_before_inv)
{
    uint32_t old_sel;
    uint32_t ccsidr;
    uint32_t sel = 0u;
    __asm__ volatile("mrc p15, 2, %0, c0, c0, 0" : "=r"(old_sel));
    __asm__ volatile("mcr p15, 2, %0, c0, c0, 0\n\tisb" :: "r"(sel) : "memory");
    __asm__ volatile("mrc p15, 1, %0, c0, c0, 0" : "=r"(ccsidr));
    uint32_t line_shift = (ccsidr & 0x7u) + 4u;
    uint32_t ways = ((ccsidr >> 3) & 0x3FFu) + 1u;
    uint32_t sets = ((ccsidr >> 13) & 0x7FFFu) + 1u;
    uint32_t way_shift = ways > 1u ? (uint32_t)__builtin_clz(ways - 1u) : 0u;
    for (uint32_t w = ways; w-- > 0u;) {
        for (uint32_t s = sets; s-- > 0u;) {
            uint32_t op = (w << way_shift) | (s << line_shift);
            if (clean_before_inv != 0u) {
                __asm__ volatile("mcr p15, 0, %0, c7, c14, 2" :: "r"(op) : "memory");
            } else {
                __asm__ volatile("mcr p15, 0, %0, c7, c6, 2" :: "r"(op) : "memory");
            }
        }
    }
    __asm__ volatile("dsb sy\n\tmcr p15, 2, %0, c0, c0, 0\n\tisb" :: "r"(old_sel) : "memory");
}

void amp_cpu1_mmu_enable(void)
{
    uint32_t control;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(control));
    cpu1_maintain_l1_dcache((control & (1u << 2)) != 0u);

    for (uint32_t index = 0u; index < SECTION_COUNT; ++index) cpu1_section_table[index] = 0u;
    cpu1_section_table[0] = NORMAL_NON_CACHEABLE;
    for (uint32_t index = 1u; index < 0x200u; ++index) {
        cpu1_section_table[index] = (index << 20) | NORMAL_WB_WA;
    }
    cpu1_section_table[0x080u] = 0x08000000u | STRONGLY_ORDERED;
    cpu1_section_table[0x0F0u] = 0x0F000000u | NORMAL_NON_CACHEABLE;
    for (uint32_t index = 0xE00u; index < 0xE03u; ++index)
        cpu1_section_table[index] = (index << 20) | DEVICE_SHAREABLE;
    for (uint32_t index = 0xE10u; index < 0xE40u; ++index)
        cpu1_section_table[index] = (index << 20) | DEVICE_SHAREABLE;
    for (uint32_t index = 0xF80u; index < 0xF90u; ++index)
        cpu1_section_table[index] = (index << 20) | DEVICE_SHAREABLE;
    cpu1_section_table[0xFFFu] = 0xFFF00000u | OCM_HIGH;
    __asm__ volatile("dsb sy" ::: "memory");

    uint32_t zero = 0u;
    uint32_t table_base = (uint32_t)(uintptr_t)cpu1_section_table;
    uint32_t domains = 0xFFFFFFFFu;
    __asm__ volatile("mcr p15, 0, %0, c8, c7, 0\n\t"
                     "mcr p15, 0, %0, c7, c5, 0\n\t"
                     "mcr p15, 0, %0, c7, c5, 6\n\t"
                     "dsb sy\n\tisb\n\t"
                     "mcr p15, 0, %0, c2, c0, 2\n\t"
                     "mcr p15, 0, %1, c2, c0, 0\n\t"
                     "mcr p15, 0, %2, c3, c0, 0\n\t"
                     "dsb sy\n\tisb"
                     :: "r"(zero), "r"(table_base | 0x5Bu), "r"(domains) : "memory");
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(control));
    control |= (1u << 12) | (1u << 11) | (1u << 2) | 1u;
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 0\n\tdsb sy\n\tisb" :: "r"(control) : "memory");
    uint32_t actlr;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(actlr));
    actlr |= (1u << 6) | (1u << 2) | (1u << 1) | (1u << 0);
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 1\n\tdsb sy\n\tisb" :: "r"(actlr) : "memory");
}

void amp_cpu1_mmu_disable(void)
{
    uint32_t zero = 0u;
    uint32_t control;
    uint32_t actlr;
    __asm__ volatile("dsb sy\n\tcpsid i\n\t"
                     "mrc p15, 0, %0, c1, c0, 0\n\t"
                     "mrc p15, 0, %1, c1, c0, 1"
                     : "=r"(control), "=r"(actlr) :: "memory");
    cpu1_maintain_l1_dcache((control & (1u << 2)) != 0u);
    /* Flush CPU1's active stack from shared PL310 L2 to DDR before turning off MMU
       (once SCTLR.M=0, CPU1 bypasses PL310 and reads pop {..., pc} straight from DDR). */
    uintptr_t sp_val;
    __asm__ volatile("mov %0, sp" : "=r"(sp_val));
    uintptr_t stack_start = sp_val & ~(uintptr_t)31u;
    uintptr_t stack_end = stack_start + 4096u;
    if (stack_end > 0x05000000u) stack_end = 0x05000000u;
    for (uintptr_t addr = stack_start; addr < stack_end; addr += 32u) {
        *(volatile uint32_t *)0xF8F027B0u = (uint32_t)addr;
    }
    *(volatile uint32_t *)0xF8F02730u = 0u;
    while (*(volatile uint32_t *)0xF8F02730u != 0u) { }
    __asm__ volatile("dsb sy" ::: "memory");
    control &= ~((1u << 12) | (1u << 11) | (1u << 2) | 1u);
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 0\n\tdsb sy\n\tisb\n\t"
                     "mcr p15, 0, %2, c8, c7, 0\n\t"
                     "mcr p15, 0, %2, c7, c5, 0\n\t"
                     "mcr p15, 0, %2, c7, c5, 6\n\t"
                     "dsb sy\n\tisb\n\t"
                     "mcr p15, 0, %1, c1, c0, 1\n\tdsb sy\n\tisb"
                     :: "r"(control), "r"(actlr & ~((1u << 6) | (1u << 2) | (1u << 1) | (1u << 0))), "r"(zero) : "memory");
}
