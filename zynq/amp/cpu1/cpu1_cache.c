#include "cache.h"

#include <stdint.h>

#define PL310_CACHE_SYNC 0xF8F02730u
#define PL310_INVALIDATE_PA 0xF8F02770u
#define PL310_CLEAN_PA 0xF8F027B0u

static inline void pl310_sync(void)
{
    *(volatile uint32_t *)PL310_CACHE_SYNC = 0u;
    while (*(volatile uint32_t *)PL310_CACHE_SYNC != 0u) {
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

void freescope_cache_enable(void) { }

void freescope_cache_clean_range(const void *address, size_t size)
{
    if (size == 0u) return;
    uintptr_t first = (uintptr_t)address & ~(uintptr_t)31u;
    uintptr_t end = ((uintptr_t)address + size + 31u) & ~(uintptr_t)31u;
    for (uintptr_t line = first; line < end; line += 32u)
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(line) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    for (uintptr_t line = first; line < end; line += 32u)
        *(volatile uint32_t *)PL310_CLEAN_PA = (uint32_t)line;
    pl310_sync();
}

void freescope_cache_clean_ranges(const FreescopeCacheRange *ranges, size_t count)
{
    for (size_t i = 0u; i < count; ++i) freescope_cache_clean_range(ranges[i].address, ranges[i].size);
}

void freescope_cache_invalidate_range(const void *address, size_t size)
{
    if (size == 0u) return;
    uintptr_t first = (uintptr_t)address & ~(uintptr_t)31u;
    uintptr_t end = ((uintptr_t)address + size + 31u) & ~(uintptr_t)31u;
    /* Outer PL310 L2 must be invalidated before inner L1 to prevent stale prefetch refill. */
    for (uintptr_t line = first; line < end; line += 32u)
        *(volatile uint32_t *)PL310_INVALIDATE_PA = (uint32_t)line;
    pl310_sync();
    for (uintptr_t line = first; line < end; line += 32u)
        __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"(line) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

void freescope_cache_disable(void)
{
    extern void amp_cpu1_mmu_disable(void);
    amp_cpu1_mmu_disable();
}
