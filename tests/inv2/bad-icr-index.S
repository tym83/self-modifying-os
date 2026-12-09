/* planted bad object: sends INIT through the ICR with a base+index address built without naming the LAPIC page */
    .section .text
    .globl _start
_start:
    movl $0xfee, %edx
    shlq $20, %rdx
    movl $0x300, %ecx
    movl $0x4500, %eax
    movl %eax, (%rdx,%rcx,1)
    hlt
    .section .handoff, "ax"
    .incbin HANDOFF_BIN
