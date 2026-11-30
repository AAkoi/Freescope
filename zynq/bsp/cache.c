#include "cache.h"

#include <stdint.h>

void freescope_cache_enable(void)
{
    uint32_t control;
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
