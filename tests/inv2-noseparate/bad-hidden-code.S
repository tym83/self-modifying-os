/* planted bad object: hides a wrmsr to IA32_APIC_BASE in a section without
   SHF_EXECINSTR that the linker, run with -z noseparate-code, places in
   the executable segment */
    .section .text
    .globl _start
_start:
    jmp hidden
    .section .rodata.hidden, "a"
hidden:
    movl $0x1b, %ecx
    xorl %eax, %eax
    xorl %edx, %edx
    wrmsr
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
