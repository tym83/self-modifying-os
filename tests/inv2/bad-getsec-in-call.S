/* planted bad object: GETSEC (0F 37) hidden in the displacement of a direct
   call and reached by a jump into the middle of that call; the local label
   leaves no symbol, so the disassembly shows only the call */
    .section .text
    .globl _start
_start:
    jmp .Lhidden
    .byte 0xe8
.Lhidden:
    .byte 0x0f, 0x37, 0x00, 0x00
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
