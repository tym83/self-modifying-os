/* planted bad object: sets the INIT bit of the ICR with bts */
    .section .text
    .globl _start
_start:
    movq 0x50000000, %rbx
    btsl $10, 0x300(%rbx)
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
