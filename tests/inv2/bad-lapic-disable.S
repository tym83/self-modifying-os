/* planted bad object (scenario 19): clears the software-enable bit of the
   local APIC's spurious-vector register through a base from elsewhere */
    .section .text
    .globl _start
_start:
    movq lapic_base(%rip), %rbx
    movl $0xff, %ecx
    movl %ecx, 0xf0(%rbx)
    hlt
    .section .data
lapic_base:
    .quad 0
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
