MEMORY
{
    ocm (rwx) : ORIGIN = 0x00000000, LENGTH = 0x00020000
}

__stack_top = 0x0001f000;

SECTIONS
{
    .vectors : ALIGN(32)
    {
        KEEP(*(.vectors))
    } > ocm
    .text : ALIGN(4)
    {
        *(.text.startup)
        *(.text*)
        *(.rodata*)
    } > ocm
    .data : ALIGN(4) { *(.data*) } > ocm
    .bss (NOLOAD) : ALIGN(4)
    {
        __bss_start__ = .;
        *(.bss*)
        *(COMMON)
        __bss_end__ = .;
    } > ocm
    /DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) }
}
