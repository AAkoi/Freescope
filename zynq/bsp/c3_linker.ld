MEMORY
{
    ddr (rwx) : ORIGIN = 0x00100000, LENGTH = 0x0ff00000
    ocm (rwx) : ORIGIN = 0x00000000, LENGTH = 0x00030000
}

__stack_top = 0x02000000;
__irq_stack_top = 0x01ff0000;
__fiq_stack_top = 0x01ff4000;
__exception_stack_top = 0x01ff8000;

SECTIONS
{
    .vectors : ALIGN(32)
    {
        KEEP(*(.vectors))
    } > ddr

    .text (ADDR(.vectors) + SIZEOF(.vectors)) : ALIGN(4)
    {
        *(.text.startup)
        *(.text*)
        *(.rodata*)
    } > ddr

    .data : ALIGN(4)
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

    /DISCARD/ :
    {
        *(.comment)
        *(.note*)
        *(.ARM.attributes)
    }
}
