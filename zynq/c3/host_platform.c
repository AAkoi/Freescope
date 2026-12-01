#include "../bsp/cache.h"
#include "../bsp/timer.h"

#include <time.h>

void freescope_timer_init(void)
{
}

void freescope_timer_stop(void)
{
}

uint64_t freescope_timer_cycles(void)
{
    return (uint64_t)clock();
}

uint32_t freescope_timer_hz(void)
{
    return (uint32_t)CLOCKS_PER_SEC;
}

void freescope_cache_enable(void)
{
}

void freescope_cache_clean_range(const void *address, size_t size)
{
    (void)address;
    (void)size;
}

void freescope_cache_clean_ranges(const FreescopeCacheRange *ranges, size_t count)
{
    (void)ranges;
    (void)count;
}

void freescope_cache_invalidate_range(const void *address, size_t size)
{
    (void)address;
    (void)size;
}

void freescope_cache_disable(void)
{
}
