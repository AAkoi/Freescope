.section .text.startup, "ax", %progbits
.align 2
.global _start
.global _boot
.global _init
.type _start, %function
.extern main
.extern __stack_top
.extern __irq_stack_top
.extern __fiq_stack_top
.extern __exception_stack_top
.extern __bss_start__
.extern __bss_end__
.extern __libc_init_array
.weak freescope_cache_disable

_boot:
    b _start

_init:
    bx lr

_start:
    ldr r0, =_vector_table
    mcr p15, 0, r0, c12, c0, 0
    dsb sy
    isb
    ldr r0, =0x00020030
    ldr r1, =0xc4000001
    str r1, [r0]
    cpsid if
    cps #0x12
    ldr sp, =__irq_stack_top
    cps #0x11
    ldr sp, =__fiq_stack_top
    cps #0x17
    ldr sp, =__exception_stack_top
    cps #0x1b
    ldr sp, =__exception_stack_top
    cps #0x13
    ldr sp, =__stack_top
    ldr r0, =0x00020030
    ldr r1, =0xc4000002
    str r1, [r0]

    mrc p15, 0, r0, c1, c0, 2
    orr r0, r0, #0x00f00000
    mcr p15, 0, r0, c1, c0, 2
    isb
    vmrs r0, fpexc
    orr r0, r0, #0x40000000
    vmsr fpexc, r0

    ldr r0, =freescope_cache_disable
    cmp r0, #0
    blxne r0

    ldr r0, =__bss_start__
    ldr r1, =__bss_end__
    ldr r3, =0x00020030
    ldr r2, =0xc4000003
    str r2, [r3]
    mov r2, #0
1:
    cmp r0, r1
    strlo r2, [r0], #4
    blo 1b

    ldr r0, =0x00020030
    ldr r1, =0xc4000004
    str r1, [r0]
    bl __libc_init_array
    ldr r0, =0x00020030
    ldr r1, =0xc4000005
    str r1, [r0]
    bl main
2:
    wfe
    b 2b
