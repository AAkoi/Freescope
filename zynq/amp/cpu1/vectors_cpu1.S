.section .vectors, "ax", %progbits
.align 5
.global vectors_cpu1
.type vectors_cpu1, %function
.extern _start
.extern freescope_gic_dispatch_irq

vectors_cpu1:
    b _start
    b freescope_undefined_handler
    b freescope_svc_handler
    b freescope_prefetch_abort_handler
    b freescope_data_abort_handler
    b freescope_reserved_handler
    b freescope_irq_handler
    b freescope_fiq_handler

.text
.align 2
.global freescope_undefined_handler
.global freescope_svc_handler
.global freescope_prefetch_abort_handler
.global freescope_data_abort_handler
.global freescope_reserved_handler
.global freescope_irq_handler
.global freescope_fiq_handler
.type freescope_undefined_handler, %function
.type freescope_svc_handler, %function
.type freescope_prefetch_abort_handler, %function
.type freescope_data_abort_handler, %function
.type freescope_reserved_handler, %function
.type freescope_irq_handler, %function
.type freescope_fiq_handler, %function

freescope_undefined_handler:
freescope_svc_handler:
freescope_prefetch_abort_handler:
freescope_data_abort_handler:
freescope_reserved_handler:
freescope_fiq_handler:
    b .

/* AAPCS-compliant IRQ handler: preserves all caller-saved GPRs and VFP/NEON
   registers (d0-d7, d16-d31, fpscr) and enforces 8-byte SP alignment. */
freescope_irq_handler:
    sub lr, lr, #4
    push {r0-r4, r12, lr}
    and r4, sp, #4
    sub sp, sp, r4
    push {r4, lr}
    vmrs r0, fpscr
    push {r0, r1}
    vpush {d0-d7}
    vpush {d16-d31}
    bl freescope_gic_dispatch_irq
    vpop {d16-d31}
    vpop {d0-d7}
    pop {r0, r1}
    vmsr fpscr, r0
    pop {r4, lr}
    add sp, sp, r4
    ldmfd sp!, {r0-r4, r12, pc}^
