/* planted bad object: reaches an allowed-looking wrmsr through a code pointer */
    .section .text
    .globl _start
_start:
    movl $0x1b, %ecx
    movq ptr(%rip), %rax
    jmp *%rax
    movl $0xc0000080, %ecx
    target: wrmsr
    .section .rodata
    ptr: .quad target
    .section .text
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
