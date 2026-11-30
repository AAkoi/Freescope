#include "cache.h"

#include <stdint.h>

static void clean_invalidate_l1_data_cache(void)
{
    uint32_t cache_size_id;
    uint32_t cache_selection = 0u;

    __asm__ volatile("mcr p15, 2, %0, c0, c0, 0\n\tisb" :: "r"(cache_selection) : "memory");
    __asm__ volatile("mrc p15, 1, %0, c0, c0, 0" : "=r"(cache_size_id));

    uint32_t line_shift = (cache_size_id & 0x7u) + 4u;
    uint32_t ways = ((cache_size_id >> 3) & 0x3ffu) + 1u;
    uint32_t sets = ((cache_size_id >> 13) & 0x7fffu) + 1u;
    uint32_t way_shift = ways > 1u ? (uint32_t)__builtin_clz(ways - 1u) : 0u;

    for (uint32_t way = ways; way-- > 0u;) {
        for (uint32_t set = sets; set-- > 0u;) {
            uint32_t operand = (way << way_shift) | (set << line_shift);
            __asm__ volatile("mcr p15, 0, %0, c7, c14, 2" :: "r"(operand) : "memory");
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

void freescope_cache_enable(void)
{
    uint32_t control;
    uint32_t zero = 0u;

    clean_invalidate_l1_data_cache();
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0\n\t"
                     "mcr p15, 0, %0, c7, c5, 6\n\t"
                     "dsb sy\n\tisb"
                     :: "r"(zero) : "memory");
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(control));
    control |= (1u << 12) | (1u << 2) | (1u << 11);
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 0\n\tdsb sy\n\tisb" :: "r"(control) : "memory");
}

void freescope_cache_clean_range(const void *address, size_t size)
{
    uintptr_t start = (uintptr_t)address & ~(uintptr_t)31u;
    uintptr_t end = ((uintptr_t)address + size + 31u) & ~(uintptr_t)31u;
    for (uintptr_t line = start; line < end; line += 32u) {
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(line) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

void freescope_cache_disable(void)
{
    uint32_t control;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(control));
    control &= ~((1u << 12) | (1u << 2) | (1u << 11));
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 0\n\tdsb sy\n\tisb" :: "r"(control) : "memory");
}
