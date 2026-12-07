/* planted bad object: writes the ICR with a string store */
    .section .text
    .globl _start
_start:
    movq 0x50000000, %rbx
    leaq 0x300(%rbx), %rdi
    movl $0x4500, %eax
    stosl
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
