.section .text.startup, "ax", %progbits
.align 2
.global _start
.type _start, %function
.extern vectors_net
.extern main
.extern __irq_stack_top
.extern __svc_stack_top
.extern __bss_start__
.extern __bss_end__
.extern __dma_nc_start__
.extern __dma_nc_end__
.extern __dma_buf_start__
.extern __dma_buf_end__
.weak freescope_cache_disable

_start:
    /* Configure IRQ mode stack (IRQs and FIQs masked). */
    mrs r0, cpsr
    bic r0, r0, #0x1f
    orr r0, r0, #0xd2
    msr cpsr_c, r0
    isb
    ldr sp, =__irq_stack_top

    /* Switch to SVC mode with IRQs/FIQs masked and configure SVC stack. */
    mrs r0, cpsr
    bic r0, r0, #0x1f
    orr r0, r0, #0xd3
    msr cpsr_c, r0
    isb
    ldr sp, =__svc_stack_top

    /* Grant CP10/CP11 access and enable VFP/NEON before entering C. */
    mrc p15, 0, r0, c1, c0, 2
    orr r0, r0, #0x00f00000
    mcr p15, 0, r0, c1, c0, 2
    isb
    vmrs r0, fpexc
    orr r0, r0, #0x40000000
    vmsr fpexc, r0

    /* Leave a pristine translation and cache state before zeroing memory. */
    ldr r0, =freescope_cache_disable
    cmp r0, #0
    blxne r0

    /* Zero .bss, .dma_nc, and .dma_buf sections. */
    ldr r0, =__bss_start__
    ldr r1, =__bss_end__
    bl zero_word_range

    ldr r0, =__dma_nc_start__
    ldr r1, =__dma_nc_end__
    bl zero_word_range

    ldr r0, =__dma_buf_start__
    ldr r1, =__dma_buf_end__
    bl zero_word_range

    /* Point VBAR to vectors_net in DDR. */
    ldr r0, =vectors_net
    mcr p15, 0, r0, c12, c0, 0
    dsb sy
    isb
    bl main
1:
    wfe
    b 1b

zero_word_range:
    mov r2, #0
2:
    cmp r0, r1
    strlo r2, [r0], #4
    blo 2b
    bx lr
