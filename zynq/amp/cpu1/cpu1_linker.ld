ENTRY(_start)
MEMORY
{
    ddr (rwx) : ORIGIN = 0x04000000, LENGTH = 0x01000000
    ocm (rw) : ORIGIN = 0x00020000, LENGTH = 0x00001000
    dma_nc (rw) : ORIGIN = 0x08000000, LENGTH = 0x00100000
    dma_buf (rw) : ORIGIN = 0x08100000, LENGTH = 0x00F00000
}
__irq_stack_top = 0x04F00000;
__svc_stack_top = 0x05000000;
SECTIONS
{
    .text : ALIGN(4)
    {
        KEEP(*(.text.entry))
        . = ALIGN(32);
        KEEP(*(.vectors))
        *(.text.startup*)
        *(.text*)
        *(.rodata*)
    } > ddr
    .data : ALIGN(4) { *(.data*) } > ddr
    .bss (NOLOAD) : ALIGN(16) { __bss_start__ = .; *(.bss*) *(COMMON) . = ALIGN(16); __bss_end__ = .; } > ddr
    .dma_nc (NOLOAD) : ALIGN(64) { *(.dma_nc*) . = ALIGN(64); } > dma_nc
    .dma_buf (NOLOAD) : ALIGN(64) { *(.dma_buf*) . = ALIGN(64); } > dma_buf
    .amp_cpu1_status 0x00020080 (NOLOAD) : ALIGN(4) { KEEP(*(.amp_cpu1_status)) } > ocm
    /DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) }
}
ASSERT(__bss_end__ <= 0x04F00000, "CPU1 image overlaps IRQ stack")
