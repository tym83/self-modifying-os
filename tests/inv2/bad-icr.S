/* planted bad object: sends INIT through the xAPIC ICR outside the handoff code */
    .section .text
    .globl _start
_start:
    movl $0xfee00300, %eax
    movl $0x00004500, (%rax)
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
