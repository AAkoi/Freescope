.section .text.entry, "ax", %progbits
.align 2
.global _start
.type _start, %function
.extern vectors_cpu1
.extern main
.extern __irq_stack_top
.extern __svc_stack_top
.extern __bss_start__
.extern __bss_end__

_start:
    cpsid if
    /* Clear SCTLR.V (Hivecs) so VBAR vector table is active. */
    mrc p15, 0, r0, c1, c0, 0
    bic r0, r0, #(1 << 13)
    mcr p15, 0, r0, c1, c0, 0
    isb
    /* Enable full access to CP10/CP11 (VFPv3 + NEON). */
    mrc p15, 0, r0, c1, c0, 2
    orr r0, r0, #(0xf << 20)
    mcr p15, 0, r0, c1, c0, 2
    isb
    mov r0, #0x40000000
    vmsr fpexc, r0
    isb
    /* Configure IRQ and SVC stacks. */
    mrs r0, cpsr
    bic r0, r0, #0x1f
    orr r0, r0, #0xd2
    msr cpsr_c, r0
    isb
    ldr sp, =__irq_stack_top
    mrs r0, cpsr
    bic r0, r0, #0x1f
    orr r0, r0, #0xd3
    msr cpsr_c, r0
    isb
    ldr sp, =__svc_stack_top
    /* Install CPU1 exception vector table. */
    ldr r0, =vectors_cpu1
    mcr p15, 0, r0, c12, c0, 0
    dsb sy
    isb
    /* Zero .bss */
    ldr r0, =__bss_start__
    ldr r1, =__bss_end__
    mov r2, #0
1:
    cmp r0, r1
    strlo r2, [r0], #4
    blo 1b
    bl main
2:
    wfi
    b 2b
