/* planted bad object: writes the ICR with add, inc and sub */
    .section .text
    .globl _start
_start:
    movq 0x50000000, %rbx
    addl $0x4500, 0x300(%rbx)
    incl 0x300(%rbx)
    subl $1, 0x310(%rbx)
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
