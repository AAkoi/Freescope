#include "timer.h"

#define GLOBAL_TIMER_LOW 0xF8F00200u
#define GLOBAL_TIMER_HIGH 0xF8F00204u
#define GLOBAL_TIMER_CONTROL 0xF8F00208u

static inline uint32_t read_register(uintptr_t address)
{
    return *(volatile uint32_t *)address;
}

static inline void write_register(uintptr_t address, uint32_t value)
{
    *(volatile uint32_t *)address = value;
}

void freescope_timer_init(void)
{
    write_register(GLOBAL_TIMER_CONTROL, 0x1u);
}

void freescope_timer_stop(void)
{
    write_register(GLOBAL_TIMER_CONTROL, 0u);
}

uint64_t freescope_timer_cycles(void)
{
    uint32_t high_first;
    uint32_t low;
    uint32_t high_second;
    do {
        high_first = read_register(GLOBAL_TIMER_HIGH);
        low = read_register(GLOBAL_TIMER_LOW);
        high_second = read_register(GLOBAL_TIMER_HIGH);
    } while (high_first != high_second);
    return ((uint64_t)high_first << 32) | low;
}

uint32_t freescope_timer_hz(void)
{
    return FREESCOPE_GLOBAL_TIMER_HZ;
}
