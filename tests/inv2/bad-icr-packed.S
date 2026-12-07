/* planted bad object: the ICR address sits unaligned in packed data, after a
   tag byte, and is loaded with an unaligned load before the store */
    .section .text
    .globl _start
_start:
    movl icr_addr(%rip), %edx
    movl $0x00004500, (%rdx)
    hlt
    .section .rodata
    .byte 0x11
icr_addr:
    .long 0xfee00300
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
