.section .text.startup, "ax", %progbits
.align 2
.global _start
.type _start, %function
.extern vectors
.extern main
.extern __stack_top

_start:
    ldr sp, =__stack_top
    ldr r0, =vectors
    mcr p15, 0, r0, c12, c0, 0
    dsb sy
    isb
    bl main
1:
    wfe
    b 1b
