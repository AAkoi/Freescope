#ifndef FREESCOPE_XIL_IO_H
#define FREESCOPE_XIL_IO_H

#include <stdint.h>

static inline uint32_t Xil_In32(uintptr_t address)
{
    return *(volatile uint32_t *)address;
}

static inline void Xil_Out32(uintptr_t address, uint32_t value)
{
    *(volatile uint32_t *)address = value;
}

static inline void Xil_DCacheFlush(void)
{
    __asm__ volatile("dsb sy" ::: "memory");
}

#endif
