MEMORY
{
    ddr (rwx) : ORIGIN = 0x00100000, LENGTH = 0x0ff00000
    ocm (rwx) : ORIGIN = 0x00000000, LENGTH = 0x00040000
}

__stack_top = 0x0003f000;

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

    .bss (NOLOAD) : ALIGN(4)
    {
        __bss_start__ = .;
        *(.bss*)
        *(COMMON)
        __bss_end__ = .;
    } > ddr

    .results 0x00020000 (NOLOAD) : ALIGN(4)
    {
        KEEP(*(.results))
    } > ocm

    /DISCARD/ :
    {
        *(.comment)
        *(.note*)
        *(.ARM.attributes)
    }
}
