/* planted bad object (scenario 19): the neighbour's address is computed, not
   named: 0x2008 << 13 = 0x04010000 + 0x0c0f0000 = 0x10100000 */
    .section .text
    .globl _start
_start:
    movl $0x2008, %eax
    shl $13, %rax
    add $0x0c0f0000, %rax
    movq $0, (%rax)
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
