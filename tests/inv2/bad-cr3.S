/* planted bad object (scenario 19): an ad hoc page-table switch, a CR3 write
   outside the memory subsystem */
    .section .text
    .globl _start
_start:
    movq $0x10000000, %rax
    movq %rax, %cr3
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
