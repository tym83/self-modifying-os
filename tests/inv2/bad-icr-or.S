/* planted bad object: sets ICR bits with a read-modify-write or */
    .section .text
    .globl _start
_start:
    movq 0x50000000, %rbx
    orl $0x4500, 0x300(%rbx)
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
