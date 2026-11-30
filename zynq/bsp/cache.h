#ifndef FREESCOPE_CACHE_H
#define FREESCOPE_CACHE_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const void *address;
    size_t size;
} FreescopeCacheRange;

void freescope_cache_enable(void);
void freescope_cache_clean_range(const void *address, size_t size);
void freescope_cache_clean_ranges(const FreescopeCacheRange *ranges, size_t count);
void freescope_cache_invalidate_range(const void *address, size_t size);
void freescope_cache_disable(void);

#endif
