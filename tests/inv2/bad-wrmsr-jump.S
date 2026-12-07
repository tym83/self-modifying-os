/* planted bad object: jumps into an allowed wrmsr after loading another MSR number */
    .section .text
    .globl _start
_start:
    movl $0x1b, %ecx
    xorl %eax, %eax
    xorl %edx, %edx
    jmp 1f
    movl $0xc0000080, %ecx
    1: wrmsr
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
