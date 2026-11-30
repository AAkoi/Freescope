#include "ps7_init.h"

#include <stdint.h>

#define PS_INIT_RESULT_ADDRESS 0x00020000u

typedef struct {
    uint32_t magic;
    uint32_t ps7_init_status;
    uint32_t boot_mode_register;
    uint32_t silicon_version;
} PsInitResult;

int main(void)
{
    PsInitResult *result = (PsInitResult *)PS_INIT_RESULT_ADDRESS;
    result->magic = 0x5053494eu;
    result->boot_mode_register = *(volatile uint32_t *)0xf800025cu;
    result->silicon_version = *(volatile uint32_t *)0xf8007080u;
    result->ps7_init_status = (uint32_t)ps7_init();
    for (;;) {
        __asm__ volatile("wfe");
    }
}
