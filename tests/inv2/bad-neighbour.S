/* planted bad object (scenario 19): time's image writes straight into the
   graph partition's memory */
    .section .text
    .globl _start
_start:
    movl $0x5a5a5a5a, 0x10100000
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
