/* planted bad object: writes IA32_APIC_BASE outside the handoff code */
    .section .text
    .globl _start
_start:
    movl $0x1b, %ecx
    xorl %eax, %eax
    xorl %edx, %edx
    wrmsr
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
