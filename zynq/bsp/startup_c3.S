.section .text.startup, "ax", %progbits
.align 2
.global _start
.global _boot
.type _start, %function
.extern main
.extern __stack_top
.extern __irq_stack_top
.extern __fiq_stack_top
.extern __exception_stack_top
.extern __bss_start__
.extern __bss_end__
.weak freescope_cache_disable

_boot:
    b _start

_start:
#if defined(C3_EXECUTION_MODEL_FREERTOS)
    ldr r0, =0x00020030
    mov r1, #1
    str r1, [r0]
#endif
#if defined(C3_EXECUTION_MODEL_FREERTOS)
    ldr r0, =_vector_table
#else
    ldr r0, =vectors
#endif
    mcr p15, 0, r0, c12, c0, 0
    dsb sy
    isb
#if defined(C3_EXECUTION_MODEL_FREERTOS)
    ldr r0, =0x00020030
    mov r1, #0x10
    str r1, [r0]
#endif
    cpsid if
    cps #0x12
    ldr sp, =__irq_stack_top
#if defined(C3_EXECUTION_MODEL_FREERTOS)
    ldr r0, =0x00020030
    mov r1, #0x12
    str r1, [r0]
#endif
    cps #0x11
    ldr sp, =__fiq_stack_top
    cps #0x17
    ldr sp, =__exception_stack_top
    cps #0x1b
    ldr sp, =__exception_stack_top
    cps #0x13
    ldr sp, =__stack_top
#if defined(C3_EXECUTION_MODEL_FREERTOS)
    ldr r0, =0x00020030
    mov r1, #2
    str r1, [r0]
#endif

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
#if defined(C3_EXECUTION_MODEL_FREERTOS)
    ldr r0, =0x00020030
    mov r1, #3
    str r1, [r0]
#endif

    ldr r0, =__bss_start__
    ldr r1, =__bss_end__
    mov r2, #0
1:
    cmp r0, r1
    strlo r2, [r0], #4
    blo 1b

#if defined(C3_EXECUTION_MODEL_FREERTOS)
    ldr r0, =0x00020030
    mov r1, #5
    str r1, [r0]
#endif
    bl main
2:
    wfe
    b 2b
