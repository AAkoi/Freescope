.section .vectors, "ax", %progbits
.align 5
.global vectors
.type vectors, %function
vectors:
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
freescope_irq_handler:
freescope_fiq_handler:
    b .
