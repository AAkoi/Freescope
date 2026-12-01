ENTRY(_vector_table)

MEMORY
{
    ddr (rwx) : ORIGIN = 0x00100000, LENGTH = 0x1FF00000
    ocm (rwx) : ORIGIN = 0x00000000, LENGTH = 0x00020000
}

__stack_top = 0x02000000;
__irq_stack_top = 0x01ff0000;
__fiq_stack_top = 0x01ff4000;
__exception_stack_top = 0x01ff8000;
__framebuffer_start = 0x10000000;
__framebuffer_end = 0x10472800;
__background_start = 0x10500000;
__background_end = 0x10972800;
end = __bss_end__;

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
        KEEP(*(.init))
        KEEP(*(.fini))
    } > ddr

    .preinit_array : ALIGN(4)
    {
        __preinit_array_start = .;
        KEEP(*(.preinit_array*))
        __preinit_array_end = .;
    } > ddr

    .init_array : ALIGN(4)
    {
        __init_array_start = .;
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        __init_array_end = .;
    } > ddr

    .ARM.exidx : ALIGN(4)
    {
        __exidx_start = .;
        *(.ARM.exidx*)
        __exidx_end = .;
    } > ddr

    .data : ALIGN(8)
    {
        *(.data*)
    } > ddr

    .bss (NOLOAD) : ALIGN(8)
    {
        __bss_start__ = .;
        *(.bss*)
        *(COMMON)
        __bss_end__ = .;
    } > ddr

    .c4_background 0x10500000 (NOLOAD) : ALIGN(64)
    {
        __c4_background_start__ = .;
        KEEP(*(.c4_background))
        __c4_background_end__ = .;
    } > ddr

    .c4_framebuffer_rle 0x11000000 (NOLOAD) : ALIGN(32)
    {
        KEEP(*(.c4_framebuffer_rle))
    } > ddr

    /DISCARD/ :
    {
        *(.comment)
        *(.note*)
        *(.ARM.attributes)
    }
}

ASSERT(ADDR(.vectors) == 0x00100000, "C4 vectors must start at 0x00100000")
ASSERT(__bss_end__ <= __irq_stack_top, "C4 BSS overlaps the exception stacks")
