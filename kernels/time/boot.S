/*
 * time: multiboot2 header, 32-bit cold entry from Limine, 64-bit handoff
 * entry (ELF entry point), interrupt stubs and the embedded handoff blob.
 */
#define TIME_BASE 0x01000000

    .section .multiboot2, "a"
    .balign 8
mb2_start:
    .long 0xE85250D6
    .long 0
    .long mb2_end - mb2_start
    .long -(0xE85250D6 + (mb2_end - mb2_start))
    .balign 8
    .short 3, 0                 /* entry address tag: 32-bit cold entry */
    .long 12
    .long _start32
    .balign 8
    .short 0, 0
    .long 8
mb2_end:

    .section .text.boot, "ax"
    .code32
    .globl _start32
_start32:
    cli
    cld
    movl %eax, %edi             /* multiboot2 magic */
    movl %ebx, %esi             /* multiboot2 info */
    /* identity map 0..4 GiB with 2 MiB pages at TIME_BASE (handoff layout) */
    movl $TIME_BASE, %ebx
    movl %ebx, %edx
    movl $(6 * 1024), %ecx
1:  movl $0, (%edx)
    addl $4, %edx
    loop 1b
    leal 0x1003(%ebx), %eax
    movl %eax, (%ebx)
    xorl %ecx, %ecx
2:  movl %ecx, %eax
    shll $12, %eax
    leal 0x2003(%ebx,%eax), %eax
    movl %eax, 0x1000(%ebx,%ecx,8)
    incl %ecx
    cmpl $4, %ecx
    jb 2b
    xorl %ecx, %ecx             /* ecx = 2 MiB page index 0..2047 */
3:  movl %ecx, %eax
    shll $21, %eax
    orl $0x83, %eax
    cmpl $1536, %ecx
    jb 4f
    orl $0x18, %eax             /* >= 3 GiB: uncached */
4:  movl %eax, 0x2000(%ebx,%ecx,8)
    movl %ecx, %eax
    shrl $11, %eax
    movl %eax, 0x2004(%ebx,%ecx,8)
    incl %ecx
    cmpl $2048, %ecx
    jb 3b
    movl %cr4, %eax
    orl $0x20, %eax
    movl %eax, %cr4
    movl %ebx, %cr3
    movl $0xC0000080, %ecx
    rdmsr
    orl $0x100, %eax
    wrmsr
    movl %cr0, %eax
    orl $0x80000001, %eax
    movl %eax, %cr0
    lgdt boot_gdtr
    ljmp $0x08, $cold64

    .code64
cold64:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw %ax, %fs
    movw %ax, %gs
    movq $cold_stack_top, %rsp
    movl %edi, %edi
    movl %esi, %esi
    xorl %ebp, %ebp
    call time_cold_main
5:  cli
    hlt
    jmp 5b

/* ELF entry point, reached through the handoff trampoline. */
    .globl _start
_start:
    cli
    call time_entry
6:  cli
    hlt
    jmp 6b

    .section .rodata.boot, "a"
    .balign 8
boot_gdt:
    .quad 0
    .quad 0x00AF9A000000FFFF
    .quad 0x00CF92000000FFFF
boot_gdtr:
    .short 23
    .long boot_gdt

/* ---- interrupt stubs ---- */
    .section .text
    .macro ISR n
isr\n:
    .if (\n == 8) || (\n >= 10 && \n <= 14) || (\n == 17) || (\n == 21) || (\n == 29) || (\n == 30)
    .else
    pushq $0
    .endif
    pushq $\n
    jmp isr_common
    .endm

    .altmacro
    .set i, 0
    .rept 256
    ISR %i
    .set i, i + 1
    .endr

isr_common:
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, %rdi
    call isr_dispatch
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
    addq $16, %rsp
    iretq

    .macro ISRADDR n
    .quad isr\n
    .endm
    .section .rodata
    .balign 8
    .globl isr_table
isr_table:
    .set i, 0
    .rept 256
    ISRADDR %i
    .set i, i + 1
    .endr

    .section .bss
    .balign 16
cold_stack:
    .skip 16384
cold_stack_top:

/* ---- the handoff blob, byte for byte as accepted ---- */
    .section .text
    .globl on_stack
on_stack:
    pushq %rbp
    movq %rsp, %rbp
    movq %rdi, %rsp
    andq $-16, %rsp
    movq %rdx, %rdi
    call *%rsi
    movq %rbp, %rsp
    popq %rbp
    ret

    .section .rodata
    .globl wasm_probe, wasm_probe_end
wasm_probe:
    .incbin "build/wasm-probe.wasm"
wasm_probe_end:

    .section .handoff, "ax"
    .balign 4096
    .globl handoff_blob
handoff_blob:
    .incbin HANDOFF_BIN
