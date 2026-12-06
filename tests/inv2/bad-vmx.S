/* planted bad object: enters VMX operation outside the handoff code */
    .section .text
    .globl _start
_start:
    vmxon (%rax)
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
