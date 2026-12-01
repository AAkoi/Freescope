#ifndef FREESCOPE_TIMER_H
#define FREESCOPE_TIMER_H

#include <stdint.h>

#define FREESCOPE_GLOBAL_TIMER_HZ 333333343u

void freescope_timer_init(void);
void freescope_timer_stop(void);
uint64_t freescope_timer_cycles(void);
uint32_t freescope_timer_hz(void);

#endif
