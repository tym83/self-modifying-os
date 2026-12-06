/*
 * Entry table, AP trampoline and park stub of the handoff blob.
 * The entry table sits at offset 0 of the blob; entry k is at k*8
 * (HANDOFF_FN_* in shared/spec.md).
 */
    .section .text.head, "ax"
    .globl handoff_head
handoff_head:
    .balign 8
    jmp ho_lapic_enable
    .balign 8
    jmp ho_lapic_id
    .balign 8
    jmp ho_lapic_eoi
    .balign 8
    jmp ho_lapic_timer
    .balign 8
    jmp ho_lapic_timer_count
    .balign 8
    jmp ho_send_ipi
    .balign 8
    jmp ho_stop_cpus
    .balign 8
    jmp ho_start_partition
    .balign 8

/*
 * Trampoline, copied to a low page (below 1 MiB) and entered either by SIPI
 * (CS = page >> 4, IP = 0) or by the firmware's warm-reset jump through
 * 0x40:0x67, which the handoff code points at the same CS:0.
 * Parameters at the offsets TP_* of handoff.c are patched in by the copier.
 */
    .section .rodata.tramp, "a"
    .globl ho_tramp_start, ho_tramp_end, ho_tramp_code32, ho_tramp_code64
    .code16
ho_tramp_start:
    cli
    cld
    movw %cs, %ax
    movw %ax, %ds
    xorl %ebx, %ebx
    movw %ax, %bx
    shll $4, %ebx               /* ebx = linear base of the page */
    lgdtl 0xF00
    movl %cr0, %eax
    orl $1, %eax
    movl %eax, %cr0
    ljmpl *0xF10

    .code32
ho_tramp_code32:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw %ax, %fs
    movw %ax, %gs
    movl %cr4, %eax
    orl $0x20, %eax             /* PAE */
    movl %eax, %cr4
    movl 0xF20(%ebx), %eax
    movl %eax, %cr3
    movl $0xC0000080, %ecx      /* EFER.LME */
    rdmsr
    orl $0x100, %eax
    wrmsr
    movl %cr0, %eax
    orl $0x80000001, %eax
    movl %eax, %cr0
    ljmpl *0xF18(%ebx)

    .code64
ho_tramp_code64:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    xorl %eax, %eax
    movw %ax, %fs
    movw %ax, %gs
    movl %ebx, %r8d             /* r8 = page base */
    movl $1, %eax
    cpuid
    shrl $24, %ebx              /* ebx = initial APIC ID */
    movl 0xF48(%r8), %ecx       /* ncpus */
    xorl %esi, %esi
1:  cmpl %ecx, %esi
    jae 9f
    cmpl %ebx, 0xF50(%r8,%rsi,4)
    je 2f
    incl %esi
    jmp 1b
2:  movq 0xF38(%r8), %rsp       /* stacks base */
    movq %rsi, %rax
    incq %rax
    imulq 0xF40(%r8), %rax
    addq %rax, %rsp
    lock incl 0xF4C(%r8)        /* started++ */
    movq 0xF30(%r8), %rdi       /* bootinfo */
    movl %ebx, %edx             /* apic id; rsi = slot */
    xorl %ebp, %ebp
    jmp *0xF28(%r8)
9:  cli
    hlt
    jmp 9b
ho_tramp_end:

/* Park stub: a stopped bootstrap CPU sits here with interrupts off. */
    .code16
    .globl ho_park_start, ho_park_end
ho_park_start:
    cli
1:  hlt
    jmp 1b
ho_park_end:
    .code64
