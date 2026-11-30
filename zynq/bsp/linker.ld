MEMORY
{
    ddr (rwx) : ORIGIN = 0x00100000, LENGTH = 0x0ff00000
    /* Only the first 192 KB of OCM is decoded at the low alias. */
    ocm (rwx) : ORIGIN = 0x00000000, LENGTH = 0x00030000
}

/* Stack lives in DDR, not in the low OCM alias.
   A first hardware run placed it at 0x0003f000 and took a data abort:
   DFSR 0x1808 (write, synchronous external abort) and DFAR 0x0003efdc.
   The 256 KB OCM is split 192 KB at 0x00000000 and 64 KB at 0xFFFC0000, so
   0x00030000..0x0003FFFF is not decoded.  DDR is initialized by ps_init.elf
   before this image is loaded, and the text already runs from 0x00100000. */
__stack_top = 0x00200000;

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
