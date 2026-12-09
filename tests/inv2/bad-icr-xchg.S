/* planted bad object: writes the ICR with xchg through a register loaded from memory */
    .section .text
    .globl _start
_start:
    movq 0x50000000, %rbx
    movl $0x4500, %eax
    xchgl %eax, 0x300(%rbx)
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
