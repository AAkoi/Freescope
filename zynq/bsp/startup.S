.section .text.startup, "ax", %progbits
.align 2
.global _start
.type _start, %function
.extern vectors
.extern main
.extern __stack_top
.extern __bss_start__
.extern __bss_end__
.weak freescope_cache_disable

_start:
    /* Start C code in a known privileged mode with IRQs masked. */
    mrs r0, cpsr
    bic r0, r0, #0x1f
    orr r0, r0, #0xd3
    msr cpsr_c, r0
    isb

    ldr sp, =__stack_top

    /* Grant CP10/CP11 access, then enable VFP/NEON before entering C. */
    mrc p15, 0, r0, c1, c0, 2
    orr r0, r0, #0x00f00000
    mcr p15, 0, r0, c1, c0, 2
    isb
    vmrs r0, fpexc
    orr r0, r0, #0x40000000
    vmsr fpexc, r0

    /* Leave a pristine translation and cache state before touching .bss. */
    ldr r0, =freescope_cache_disable
    cmp r0, #0
    blxne r0

    /* Clear zero-initialized globals for each volatile image run. */
    ldr r0, =__bss_start__
    ldr r1, =__bss_end__
    mov r2, #0
1:
    cmp r0, r1
    strlo r2, [r0], #4
    blo 1b

    ldr r0, =vectors
    mcr p15, 0, r0, c12, c0, 0
    dsb sy
    isb
    bl main
1:
    wfe
    b 1b
