#include "lwip/sys.h"
#include "timer.h"

#include <stddef.h>
#include <stdint.h>

static uint32_t g_rand_state = 0x5A17C39Du;

u32_t sys_now(void)
{
    uint64_t cycles = freescope_timer_cycles();
    uint64_t hz = (uint64_t)freescope_timer_hz();
    uint64_t sec = cycles / hz;
    uint64_t rem = cycles % hz;
    return (u32_t)(sec * 1000ULL + (rem * 1000ULL) / hz);
}

uint32_t freescope_lwip_rand(void)
{
    uint32_t x = g_rand_state ^ (uint32_t)freescope_timer_cycles();
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rand_state = (x != 0u) ? x : 0x13579BDFu;
    return g_rand_state;
}

/* Minimal freestanding libc functions required by lwIP 2.1.1 under -nostdlib. */
void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d == s || n == 0u) {
        return dst;
    }
    if (d < s) {
        for (size_t i = 0u; i < n; ++i) {
            d[i] = s[i];
        }
    } else {
        for (size_t i = n; i > 0u; --i) {
            d[i - 1u] = s[i - 1u];
        }
    }
    return dst;
}

size_t strlen(const char *s)
{
    size_t n = 0u;
    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0u; i < n; ++i) {
        if (a[i] != b[i] || a[i] == '\0') {
            return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
        }
    }
    return 0;
}

int atoi(const char *s)
{
    int sign = 1;
    int val = 0;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') {
        ++s;
    }
    if (*s == '-') {
        sign = -1;
        ++s;
    } else if (*s == '+') {
        ++s;
    }
    while (*s >= '0' && *s <= '9') {
        val = val * 10 + (*s - '0');
        ++s;
    }
    return sign * val;
}
