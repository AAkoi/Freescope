MEMORY
{
    /* Only the first 192 KB of OCM is decoded at the low alias. */
    ocm     (rwx) : ORIGIN = 0x00000000, LENGTH = 0x00030000
    /* Code, data, BSS, and SVC/IRQ stacks live in lower DDR. */
    ddr     (rwx) : ORIGIN = 0x00100000, LENGTH = 0x07F00000
    /* Dedicated 1 MiB Non-Cacheable section (MMU section 0x080) for GEM0 DMA BDs. */
    dma_nc  (rw)  : ORIGIN = 0x08000000, LENGTH = 0x00100000
    /* 31 MiB Cacheable WB-WA DDR pool for 32-byte aligned packet/lwIP/waveform buffers. */
    dma_buf (rw)  : ORIGIN = 0x08100000, LENGTH = 0x01F00000
}

/* 8-byte aligned stacks in DDR: 128 KiB IRQ stack + generous SVC stack. */
__irq_stack_top = 0x007E0000;
__svc_stack_top = 0x00800000;

SECTIONS
{
    .vectors : ALIGN(32)
    {
        KEEP(*(.vectors))
    } > ddr

    .text : ALIGN(4)
    {
        *(.text.startup)
        *(.text*)
        *(.rodata*)
    } > ddr

    .data : ALIGN(4)
    {
        *(.data*)
    } > ddr

    .bss (NOLOAD) : ALIGN(16)
    {
        __bss_start__ = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(16);
        __bss_end__ = .;
    } > ddr

    .dma_nc (NOLOAD) : ALIGN(64)
    {
        __dma_nc_start__ = .;
        *(.dma_nc*)
        . = ALIGN(64);
        __dma_nc_end__ = .;
    } > dma_nc

    .dma_buf (NOLOAD) : ALIGN(64)
    {
        __dma_buf_start__ = .;
        *(.dma_buf*)
        . = ALIGN(64);
        __dma_buf_end__ = .;
    } > dma_buf

    .net_status 0x00020000 (NOLOAD) : ALIGN(4)
    {
        KEEP(*(.net_status))
    } > ocm

    /DISCARD/ :
    {
        *(.comment)
        *(.note*)
        *(.ARM.attributes)
    }
}

ASSERT(__bss_end__ <= (__irq_stack_top - 0x20000), ".bss overlaps reserved IRQ stack headroom")
ASSERT(__irq_stack_top < __svc_stack_top, "IRQ stack top must lie below SVC stack top")
ASSERT(__dma_nc_end__ <= 0x08100000, ".dma_nc exceeds dedicated 1 MiB Strongly-Ordered MMU section")
ASSERT(__dma_buf_end__ <= 0x0A000000, ".dma_buf exceeds reserved DMA buffer region")
