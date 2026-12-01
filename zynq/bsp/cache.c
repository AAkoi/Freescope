#include "cache.h"

#include "mmu.h"

#include <stdint.h>

#ifndef FREESCOPE_CACHE_MODE
#define FREESCOPE_CACHE_MODE 0
#endif

#define PL310_BASE 0xF8F02000u
#define PL310_CONTROL (PL310_BASE + 0x0100u)
#define PL310_AUX_CONTROL (PL310_BASE + 0x0104u)
#define PL310_TAG_RAM_CONTROL (PL310_BASE + 0x0108u)
#define PL310_DATA_RAM_CONTROL (PL310_BASE + 0x010Cu)
#define PL310_RAW_INTERRUPT_STATUS (PL310_BASE + 0x021Cu)
#define PL310_INTERRUPT_CLEAR (PL310_BASE + 0x0220u)
#define PL310_CACHE_SYNC (PL310_BASE + 0x0730u)
#define PL310_INVALIDATE_PA (PL310_BASE + 0x0770u)
#define PL310_INVALIDATE_WAY (PL310_BASE + 0x077Cu)
#define PL310_CLEAN_PA (PL310_BASE + 0x07B0u)
#define PL310_CLEAN_INVALIDATE_WAY (PL310_BASE + 0x07FCu)
#define SLCR_UNLOCK 0xF8000008u
#define SLCR_LOCK 0xF8000004u
#define SLCR_L2C_RAM 0xF8000A1Cu
#define SCU_CONTROL 0xF8F00000u

static inline void data_sync_barrier(void)
{
    __asm__ volatile("dsb sy" ::: "memory");
}

static void maintain_l1_data_cache(uint32_t clean_before_invalidate)
{
    uint32_t old_selection;
    uint32_t cache_size_id;
    uint32_t cache_selection = 0u;

    __asm__ volatile("mrc p15, 2, %0, c0, c0, 0" : "=r"(old_selection));
    __asm__ volatile("mcr p15, 2, %0, c0, c0, 0\n\tisb"
                     :: "r"(cache_selection) : "memory");
    __asm__ volatile("mrc p15, 1, %0, c0, c0, 0" : "=r"(cache_size_id));

    uint32_t line_shift = (cache_size_id & 0x7u) + 4u;
    uint32_t ways = ((cache_size_id >> 3) & 0x3FFu) + 1u;
    uint32_t sets = ((cache_size_id >> 13) & 0x7FFFu) + 1u;
    uint32_t way_shift = ways > 1u ? (uint32_t)__builtin_clz(ways - 1u) : 0u;

    for (uint32_t way = ways; way-- > 0u;) {
        for (uint32_t set = sets; set-- > 0u;) {
            uint32_t operand = (way << way_shift) | (set << line_shift);
            if (clean_before_invalidate != 0u) {
                __asm__ volatile("mcr p15, 0, %0, c7, c14, 2" :: "r"(operand) : "memory");
            } else {
                __asm__ volatile("mcr p15, 0, %0, c7, c6, 2" :: "r"(operand) : "memory");
            }
        }
    }

    __asm__ volatile("dsb sy\n\tmcr p15, 2, %0, c0, c0, 0\n\tisb"
                     :: "r"(old_selection) : "memory");
}

static void invalidate_l1_instruction_and_branch_caches(void)
{
    uint32_t zero = 0u;
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0\n\t"
                     "mcr p15, 0, %0, c7, c5, 6\n\t"
                     "dsb sy\n\tisb"
                     :: "r"(zero) : "memory");
}

static void invalidate_tlb(void)
{
    uint32_t zero = 0u;
    __asm__ volatile("mcr p15, 0, %0, c8, c7, 0\n\tdsb sy\n\tisb"
                     :: "r"(zero) : "memory");
}

static inline void pl310_cache_sync(void)
{
    *(volatile uint32_t *)PL310_CACHE_SYNC = 0u;
    while (*(volatile uint32_t *)PL310_CACHE_SYNC != 0u) {
    }
    data_sync_barrier();
}

static void pl310_wait_for_way_operation(uint32_t address)
{
    while ((*(volatile uint32_t *)address & 0xFFFFu) != 0u) {
    }
}

static void pl310_disable(void)
{
    volatile uint32_t *control = (volatile uint32_t *)PL310_CONTROL;
    if ((*control & 1u) != 0u) {
        *(volatile uint32_t *)PL310_CLEAN_INVALIDATE_WAY = 0xFFFFu;
        pl310_wait_for_way_operation(PL310_CLEAN_INVALIDATE_WAY);
        pl310_cache_sync();
        *control = 0u;
        data_sync_barrier();
    }
}

#if FREESCOPE_CACHE_MODE == 2
static void pl310_enable(void)
{
    volatile uint32_t *control = (volatile uint32_t *)PL310_CONTROL;

    *control = 0u;
    data_sync_barrier();
    *(volatile uint32_t *)PL310_AUX_CONTROL |= 0x72360000u;
    *(volatile uint32_t *)PL310_TAG_RAM_CONTROL = 0x00000111u;
    *(volatile uint32_t *)PL310_DATA_RAM_CONTROL = 0x00000121u;
    data_sync_barrier();

    *(volatile uint32_t *)PL310_INVALIDATE_WAY = 0xFFFFu;
    pl310_wait_for_way_operation(PL310_INVALIDATE_WAY);
    pl310_cache_sync();

    uint32_t raw_interrupts = *(volatile uint32_t *)PL310_RAW_INTERRUPT_STATUS;
    *(volatile uint32_t *)PL310_INTERRUPT_CLEAR = raw_interrupts;

    *(volatile uint32_t *)SLCR_UNLOCK = 0x0000DF0Du;
    *(volatile uint32_t *)SLCR_L2C_RAM = 0x00020202u;
    *(volatile uint32_t *)SLCR_LOCK = 0x0000767Bu;
    data_sync_barrier();

    *control |= 1u;
    data_sync_barrier();
    pl310_cache_sync();

    uint32_t auxiliary_control;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(auxiliary_control));
    auxiliary_control |= (1u << 2) | (1u << 1);
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 1\n\tdsb sy\n\tisb"
                     :: "r"(auxiliary_control) : "memory");
}
#endif

static void clean_range_l1(const void *address, size_t size)
{
    if (size == 0u) {
        return;
    }
    uintptr_t start = (uintptr_t)address & ~(uintptr_t)31u;
    uintptr_t end = ((uintptr_t)address + size + 31u) & ~(uintptr_t)31u;
    for (uintptr_t line = start; line < end; line += 32u) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(line) : "memory");
    }
}

static void clean_range_l2(const void *address, size_t size)
{
#if FREESCOPE_CACHE_MODE == 2
    if (size == 0u) {
        return;
    }
    uintptr_t start = (uintptr_t)address & ~(uintptr_t)31u;
    uintptr_t end = ((uintptr_t)address + size + 31u) & ~(uintptr_t)31u;
    for (uintptr_t line = start; line < end; line += 32u) {
        *(volatile uint32_t *)PL310_CLEAN_PA = (uint32_t)line;
    }
#else
    (void)address;
    (void)size;
#endif
}

void freescope_cache_enable(void)
{
    freescope_cache_disable();

#if FREESCOPE_CACHE_MODE == 1 || FREESCOPE_CACHE_MODE == 2
    freescope_mmu_enable();
#else
    uint32_t control;
    maintain_l1_data_cache(0u);
    invalidate_l1_instruction_and_branch_caches();
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(control));
    control |= (1u << 12) | (1u << 2) | (1u << 11);
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 0\n\tdsb sy\n\tisb"
                     :: "r"(control) : "memory");
#endif

#if FREESCOPE_CACHE_MODE == 2
    pl310_enable();
#endif
}

void freescope_cache_clean_range(const void *address, size_t size)
{
    clean_range_l1(address, size);
    data_sync_barrier();
    clean_range_l2(address, size);
#if FREESCOPE_CACHE_MODE == 2
    pl310_cache_sync();
#endif
}

void freescope_cache_clean_ranges(const FreescopeCacheRange *ranges, size_t count)
{
    for (size_t index = 0u; index < count; ++index) {
        clean_range_l1(ranges[index].address, ranges[index].size);
    }
    data_sync_barrier();
    for (size_t index = 0u; index < count; ++index) {
        clean_range_l2(ranges[index].address, ranges[index].size);
    }
#if FREESCOPE_CACHE_MODE == 2
    pl310_cache_sync();
#endif
}

void freescope_cache_invalidate_range(const void *address, size_t size)
{
    if (size == 0u) {
        return;
    }
    uintptr_t start = (uintptr_t)address & ~(uintptr_t)31u;
    uintptr_t end = ((uintptr_t)address + size + 31u) & ~(uintptr_t)31u;
#if FREESCOPE_CACHE_MODE == 2
    /* Outer cache (PL310 L2) must be invalidated before inner L1 to prevent
       speculative prefetch from refilling L1 with stale L2 lines. */
    for (uintptr_t line = start; line < end; line += 32u) {
        *(volatile uint32_t *)PL310_INVALIDATE_PA = (uint32_t)line;
    }
    pl310_cache_sync();
#endif
    for (uintptr_t line = start; line < end; line += 32u) {
        __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"(line) : "memory");
    }
    data_sync_barrier();
}

void freescope_cache_disable(void)
{
    uint32_t control;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(control));
    maintain_l1_data_cache((control & (1u << 2)) != 0u);
    pl310_disable();

    control &= ~((1u << 12) | (1u << 11) | (1u << 2) | (1u << 0));
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 0\n\tdsb sy\n\tisb"
                     :: "r"(control) : "memory");

    invalidate_tlb();
    invalidate_l1_instruction_and_branch_caches();

    uint32_t auxiliary_control;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(auxiliary_control));
    auxiliary_control &= ~((1u << 6) | (1u << 2) | (1u << 1) | (1u << 0));
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 1\n\tdsb sy\n\tisb"
                     :: "r"(auxiliary_control) : "memory");

    volatile uint32_t *scu_control = (volatile uint32_t *)SCU_CONTROL;
    *scu_control &= ~1u;
    data_sync_barrier();
}
