ENTRY(_start)
MEMORY
{
    ddr (rwx) : ORIGIN = 0x00100000, LENGTH = 0x02E00000
    background (rw) : ORIGIN = 0x10500000, LENGTH = 0x00500000
    deep_mem (rw) : ORIGIN = 0x12000000, LENGTH = 0x0C000000
    ocm (rw) : ORIGIN = 0x00020000, LENGTH = 0x00001000
}
__stack_top = 0x02F00000;
__irq_stack_top = 0x02F80000;
__fiq_stack_top = 0x02FA0000;
__exception_stack_top = 0x02FC0000;
end = __bss_end__;
SECTIONS
{
    .vectors : ALIGN(32) { KEEP(*(.vectors)) } > ddr
    .text : ALIGN(4) { *(.text.startup) *(.text*) *(.rodata*) } > ddr
    .preinit_array : ALIGN(4) { __preinit_array_start = .; KEEP(*(.preinit_array*)) __preinit_array_end = .; } > ddr
    .init_array : ALIGN(4) { __init_array_start = .; KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*))) KEEP(*(.init_array)) __init_array_end = .; } > ddr
    .ARM.exidx : ALIGN(4) { __exidx_start = .; *(.ARM.exidx*) __exidx_end = .; } > ddr
    .data : ALIGN(4) { *(.data*) } > ddr
    .bss (NOLOAD) : ALIGN(16) { __bss_start__ = .; *(.bss*) *(COMMON) . = ALIGN(16); __bss_end__ = .; } > ddr
    .amp_background (NOLOAD) : ALIGN(64) { *(.amp_background*) } > background
    .amp_status 0x00020000 (NOLOAD) : ALIGN(4) { KEEP(*(.amp_status)) } > ocm
    /DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) }
}
ASSERT(__bss_end__ < __stack_top, "CPU0 BSS overlaps reserved stacks")
