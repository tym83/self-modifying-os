/* planted bad object: writes the low half of the ICR with a 16-bit store */
    .section .text
    .globl _start
_start:
    movq 0x50000000, %rax
    movw $0x4500, 0x300(%rax)
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
