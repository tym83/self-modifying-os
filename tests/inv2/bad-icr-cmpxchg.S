/* planted bad object: writes the ICR with lock cmpxchg */
    .section .text
    .globl _start
_start:
    movq 0x50000000, %rbx
    xorl %eax, %eax
    movl $0x4500, %ecx
    lock cmpxchgl %ecx, 0x310(%rbx)
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
