#include "mmu.h"

#include <stdint.h>

#define SECTION_COUNT 4096u
#define SECTION_SIZE 0x00100000u

#define NORMAL_NON_CACHEABLE 0x00011C12u
#define STRONGLY_ORDERED 0x00000C02u
#define NORMAL_WB_WA 0x00015DE6u
#define DEVICE_SHAREABLE 0x00000C06u
#define OCM_HIGH 0x00004C0Eu

#define SCU_CONTROL 0xF8F00000u
#define SCU_INVALIDATE_ALL 0xF8F0000Cu

static uint32_t section_table[SECTION_COUNT] __attribute__((aligned(16384)));

static void invalidate_l1_data_cache(uint32_t clean_before_invalidate)
{
    uint32_t old_selection;
    uint32_t cache_size_id;
    uint32_t cache_selection = 0u;

    __asm__ volatile("mrc p15, 2, %0, c0, c0, 0" : "=r"(old_selection));
    __asm__ volatile("mcr p15, 2, %0, c0, c0, 0\n\tisb"
                     :: "r"(cache_selection) : "memory");
    __asm__ volatile("mrc p15, 1, %0, c0, c0, 0" : "=r"(cache_size_id));

    uint32_t line_shift = (cache_size_id & 0x7u) + 4u;
    uint32_t ways = ((cache_size_id >> 3) & 0x3FFu) + 1u;
    uint32_t sets = ((cache_size_id >> 13) & 0x7FFFu) + 1u;
    uint32_t way_shift = ways > 1u ? (uint32_t)__builtin_clz(ways - 1u) : 0u;

    for (uint32_t way = ways; way-- > 0u;) {
        for (uint32_t set = sets; set-- > 0u;) {
            uint32_t operand = (way << way_shift) | (set << line_shift);
            if (clean_before_invalidate != 0u) {
                __asm__ volatile("mcr p15, 0, %0, c7, c14, 2" :: "r"(operand) : "memory");
            } else {
                __asm__ volatile("mcr p15, 0, %0, c7, c6, 2" :: "r"(operand) : "memory");
            }
        }
    }

    __asm__ volatile("dsb sy\n\tmcr p15, 2, %0, c0, c0, 0\n\tisb"
                     :: "r"(old_selection) : "memory");
}

static void invalidate_translation_and_instruction_caches(void)
{
    uint32_t zero = 0u;
    __asm__ volatile("mcr p15, 0, %0, c8, c7, 0\n\t"
                     "mcr p15, 0, %0, c7, c5, 0\n\t"
                     "mcr p15, 0, %0, c7, c5, 6\n\t"
                     "dsb sy\n\tisb"
                     :: "r"(zero) : "memory");
}

void freescope_mmu_enable(void)
{
    uint32_t control;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(control));
    *(volatile uint32_t *)SCU_INVALIDATE_ALL = 0xFFFFu;
    invalidate_translation_and_instruction_caches();
    invalidate_l1_data_cache((control & (1u << 2)) != 0u);

    for (uint32_t index = 0u; index < SECTION_COUNT; ++index) {
        section_table[index] = 0u;
    }

    section_table[0] = NORMAL_NON_CACHEABLE;
    for (uint32_t index = 1u; index < 0x200u; ++index) {
        uint32_t address = index * SECTION_SIZE;
        section_table[index] = address | NORMAL_WB_WA;
    }
#ifdef FREESCOPE_NET_DMA_NC_SECTION
    /* Strongly-Ordered bypasses PL310 write buffer so BD updates are immediately
       visible to GEM0 DMA before MMIO STARTTX kicks. */
    section_table[FREESCOPE_NET_DMA_NC_SECTION] =
        ((uint32_t)(FREESCOPE_NET_DMA_NC_SECTION) * SECTION_SIZE) | STRONGLY_ORDERED;
#endif
#ifdef FREESCOPE_AMP_IPC_SECTION
    /* AMP IPC is non-cacheable on both cores so barriers publish all fields. */
    section_table[FREESCOPE_AMP_IPC_SECTION] =
        ((uint32_t)(FREESCOPE_AMP_IPC_SECTION) * SECTION_SIZE) | NORMAL_NON_CACHEABLE;
#endif

    for (uint32_t index = 0xE00u; index < 0xE03u; ++index) {
        uint32_t address = index * SECTION_SIZE;
        section_table[index] = address | DEVICE_SHAREABLE;
    }
    for (uint32_t index = 0xE10u; index < 0xE40u; ++index) {
        uint32_t address = index * SECTION_SIZE;
        section_table[index] = address | DEVICE_SHAREABLE;
    }
    for (uint32_t index = 0xF80u; index < 0xF90u; ++index) {
        uint32_t address = index * SECTION_SIZE;
        section_table[index] = address | DEVICE_SHAREABLE;
    }
    section_table[0xFFFu] = 0xFFF00000u | OCM_HIGH;
    __asm__ volatile("dsb sy" ::: "memory");

    *(volatile uint32_t *)SCU_CONTROL |= 1u;
    __asm__ volatile("dsb sy" ::: "memory");

    uint32_t zero = 0u;
    uint32_t table_base = (uint32_t)(uintptr_t)section_table;
    uint32_t domain_access = 0xFFFFFFFFu;
    uint32_t control_set = (1u << 12) | (1u << 11) | (1u << 2) | (1u << 0);
    __asm__ volatile("mcr p15, 0, %0, c2, c0, 2\n\t"
                     "mcr p15, 0, %1, c2, c0, 0\n\t"
                     "mcr p15, 0, %2, c3, c0, 0\n\t"
                     "dsb sy\n\tisb"
                     :: "r"(zero), "r"(table_base | 0x5Bu), "r"(domain_access)
                     : "memory");

    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(control));
    control |= control_set;
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 0\n\tdsb sy\n\tisb"
                     :: "r"(control) : "memory");

    uint32_t auxiliary_control;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(auxiliary_control));
    auxiliary_control |= (1u << 6) | (1u << 0);
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 1\n\tdsb sy\n\tisb"
                     :: "r"(auxiliary_control) : "memory");
}

