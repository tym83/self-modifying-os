/*
 * Handoff code: the only code of the system that sends INIT and SIPI,
 * writes IA32_APIC_BASE or touches the interrupt command register.
 *
 * Built into one position-independent flat blob (see Makefile) that every
 * kernel embeds byte for byte in its .handoff section. No writable data, no
 * calls outside the blob. Kernels reach it through the entry table in
 * handoff_head.S.
 */
#include "../gen/selfos.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;

#define HIDDEN __attribute__((visibility("hidden")))

/* Offsets of the trampoline parameter block inside the low page. */
#define TP_GDTR 0xF00
#define TP_FAR32 0xF10
#define TP_FAR64 0xF18
#define TP_CR3 0xF20
#define TP_ENTRY 0xF28
#define TP_BOOTINFO 0xF30
#define TP_STACKS 0xF38
#define TP_STACK_SIZE 0xF40
#define TP_NCPUS 0xF48
#define TP_STARTED 0xF4C
#define TP_APIC_IDS 0xF50
#define TP_GDT 0xF80

#define MSR_APIC_BASE 0x1B
#define LAPIC_ID 0x20
#define LAPIC_TPR 0x80
#define LAPIC_EOI 0xB0
#define LAPIC_SVR 0xF0
#define LAPIC_ICR_LO 0x300
#define LAPIC_ICR_HI 0x310
#define LAPIC_LVT_TIMER 0x320
#define LAPIC_TIMER_INIT 0x380
#define LAPIC_TIMER_CUR 0x390
#define LAPIC_TIMER_DIV 0x3E0
#define ICR_PENDING (1u << 12)
#define ICR_INIT 0x00004500u
#define ICR_SIPI 0x00004600u

extern const u8 ho_tramp_start[] HIDDEN;
extern const u8 ho_tramp_end[] HIDDEN;
extern const u8 ho_tramp_code32[] HIDDEN;
extern const u8 ho_tramp_code64[] HIDDEN;
extern const u8 ho_park_start[] HIDDEN;
extern const u8 ho_park_end[] HIDDEN;

HIDDEN void *memcpy(void *d, const void *s, unsigned long n)
{
    u8 *dd = d;
    const u8 *ss = s;
    while (n--)
        *dd++ = *ss++;
    return d;
}

HIDDEN void *memset(void *d, int c, unsigned long n)
{
    u8 *dd = d;
    while (n--)
        *dd++ = (u8)c;
    return d;
}

static inline void outb(u16 port, u8 v) { __asm__ volatile("outb %0, %1" ::"a"(v), "Nd"(port)); }
static inline u32 inl(u16 port)
{
    u32 v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline u64 rdmsr(u32 msr)
{
    u32 lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((u64)hi << 32) | lo;
}
static inline u64 read_cr3(void)
{
    u64 v;
    __asm__ volatile("mov %%cr3, %0" : "=r"(v));
    return v;
}
static inline void write_cr3(u64 v) { __asm__ volatile("mov %0, %%cr3" ::"r"(v) : "memory"); }
static inline u64 irq_save(void)
{
    u64 f;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(f)::"memory");
    return f;
}
static inline void irq_restore(u64 f) { __asm__ volatile("pushq %0; popfq" ::"r"(f) : "memory", "cc"); }
static inline void cpu_pause(void) { __asm__ volatile("pause"); }

static u64 lapic_base(void) { return rdmsr(MSR_APIC_BASE) & 0x000FFFFFFFFFF000ull; }
static u32 lapic_rd(u32 reg) { return *(volatile u32 *)(lapic_base() + reg); }
static void lapic_wr(u32 reg, u32 v) { *(volatile u32 *)(lapic_base() + reg) = v; }

HIDDEN void ho_lapic_enable(void)
{
    lapic_wr(LAPIC_TPR, 0);
    lapic_wr(LAPIC_SVR, 0x100 | (u32)SO_VEC_SPURIOUS);
}

HIDDEN u32 ho_lapic_id(void) { return lapic_rd(LAPIC_ID) >> 24; }

HIDDEN void ho_lapic_eoi(void) { lapic_wr(LAPIC_EOI, 0); }

HIDDEN void ho_lapic_timer(u32 vector, u32 count, u32 periodic)
{
    lapic_wr(LAPIC_TIMER_DIV, 0x3); /* divide by 16 */
    lapic_wr(LAPIC_LVT_TIMER, (vector & 0x100FF) | (periodic ? (1u << 17) : 0));
    lapic_wr(LAPIC_TIMER_INIT, count);
}

HIDDEN u32 ho_lapic_timer_count(void) { return lapic_rd(LAPIC_TIMER_CUR); }

static void icr_wait(void)
{
    while (lapic_rd(LAPIC_ICR_LO) & ICR_PENDING)
        cpu_pause();
}

static void icr_send(u32 apic, u32 low)
{
    icr_wait();
    lapic_wr(LAPIC_ICR_HI, apic << 24);
    lapic_wr(LAPIC_ICR_LO, low);
    icr_wait();
}

HIDDEN i32 ho_send_ipi(u32 apic, u32 vector)
{
    if (vector < 0x20 || vector > 0xFF || apic > 0xFE)
        return -1;
    u64 f = irq_save();
    icr_send(apic, vector);
    irq_restore(f);
    return 0;
}

/* ACPI PM timer: 3.579545 MHz, 24 bits at least. */
static void delay_us(u32 port, u32 us)
{
    u32 need = (u32)(((u64)us * 3580) / 1000) + 1;
    u32 start = inl((u16)port) & 0xFFFFFF;
    for (;;) {
        u32 now = inl((u16)port) & 0xFFFFFF;
        if (((now - start) & 0xFFFFFF) >= need)
            return;
        /* Read the timer port rarely: under TCG every port read takes the
           emulator's global lock, and a CPU polling it without pause keeps
           the halted target CPUs from taking their INIT and SIPI for seconds. */
        for (int i = 0; i < 256; i++)
            cpu_pause();
    }
}

/* Identity map of 0..4 GiB with 2 MiB pages; >= 3 GiB uncached (MMIO). */
static void build_identity(u64 pt)
{
    memset((void *)pt, 0, 6 * 4096);
    u64 *pml4 = (u64 *)pt;
    u64 *pdpt = (u64 *)(pt + 0x1000);
    pml4[0] = (pt + 0x1000) | 3;
    for (u64 i = 0; i < 4; i++) {
        u64 *pd = (u64 *)(pt + 0x2000 + i * 0x1000);
        pdpt[i] = (pt + 0x2000 + i * 0x1000) | 3;
        for (u64 j = 0; j < 512; j++) {
            u64 addr = (i * 512 + j) << 21;
            pd[j] = addr | 0x83 | (i == 3 ? 0x18 : 0);
        }
    }
}

struct elf64_ehdr {
    u8 ident[16];
    u16 type, machine;
    u32 version;
    u64 entry, phoff, shoff;
    u32 flags;
    u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};

struct elf64_phdr {
    u32 type, flags;
    u64 offset, vaddr, paddr, filesz, memsz, align;
};

static int in_range(u64 a, u64 n, u64 lo, u64 hi) { return a >= lo && n <= hi - lo && a - lo <= hi - lo - n; }

/* Returns the entry point, or 0 if the image is not acceptable. */
static u64 load_elf(const struct so_handoff_req *r)
{
    const struct elf64_ehdr *e = (const void *)r->image_addr;
    if (r->image_size < sizeof(*e))
        return 0;
    if (e->ident[0] != 0x7F || e->ident[1] != 'E' || e->ident[2] != 'L' || e->ident[3] != 'F' || e->ident[4] != 2 ||
        e->machine != 62 || e->phentsize != sizeof(struct elf64_phdr))
        return 0;
    if (!in_range(e->phoff, (u64)e->phnum * sizeof(struct elf64_phdr), 0, r->image_size))
        return 0;
    u64 lo = r->part_base + SO_PART_IMAGE_OFFSET, hi = r->part_base + r->part_size;
    const struct elf64_phdr *ph = (const void *)(r->image_addr + e->phoff);
    for (u16 i = 0; i < e->phnum; i++) {
        if (ph[i].type != 1 || ph[i].memsz == 0)
            continue;
        if (!in_range(ph[i].paddr, ph[i].memsz, lo, hi) || ph[i].filesz > ph[i].memsz ||
            !in_range(ph[i].offset, ph[i].filesz, 0, r->image_size))
            return 0;
    }
    if (!in_range(e->entry, 1, lo, hi))
        return 0;
    for (u16 i = 0; i < e->phnum; i++) {
        if (ph[i].type != 1 || ph[i].memsz == 0)
            continue;
        memcpy((void *)ph[i].paddr, (const void *)(r->image_addr + ph[i].offset), ph[i].filesz);
        memset((void *)(ph[i].paddr + ph[i].filesz), 0, ph[i].memsz - ph[i].filesz);
    }
    return e->entry;
}

static void set_warm_reset(u64 page)
{
    outb(0x70, (u8)SO_CMOS_SHUTDOWN_REG);
    outb(0x71, (u8)SO_CMOS_SHUTDOWN_JMP);
    u64 v = SO_WARM_RESET_VECTOR;
    __asm__("" : "+r"(v)); /* a real low-memory address, not a null-based object */
    ((volatile u16 *)v)[0] = 0;
    ((volatile u16 *)v)[1] = (u16)(page >> 4);
}

static int req_ok(const struct so_handoff_req *r)
{
    if (r->ncpus == 0 || r->ncpus > SO_PART_MAX_CPUS)
        return 0;
    if (r->tramp_page >= 0x100000 || (r->tramp_page & 0xFFF) || r->park_page >= 0x100000 || (r->park_page & 0xFFF))
        return 0;
    if ((r->part_base & 0x1FFFFF) || r->part_size < 2 * SO_PART_IMAGE_OFFSET || r->part_base + r->part_size > 0x100000000ull)
        return 0;
    if (r->scratch & 0xFFF)
        return 0;
    return 1;
}

/*
 * A bootstrap CPU that sits in HLT with interrupts off takes an INIT at once
 * on hardware, but QEMU under TCG only looks at a halted CPU's pending INIT
 * when some other wake-up event arrives. A SIPI is such an event, and the
 * bootstrap CPU ignores SIPI by definition (it never waits for one: Intel SDM
 * vol. 3, 9.4.4), so one SIPI after the INIT is harmless on hardware and
 * makes the emulator act on the INIT.
 */
static void wake_bsp(const struct so_handoff_req *r, u64 page)
{
    for (u32 i = 0; i < r->ncpus; i++)
        if (r->apic_ids[i] == r->bsp_apic)
            icr_send(r->apic_ids[i], ICR_SIPI | (u32)(page >> 12));
}

static void stop_cpus(const struct so_handoff_req *r)
{
    memcpy((void *)r->park_page, ho_park_start, (u64)(ho_park_end - ho_park_start));
    for (u32 i = 0; i < r->ncpus; i++) {
        if (r->apic_ids[i] == r->bsp_apic)
            set_warm_reset(r->park_page);
        icr_send(r->apic_ids[i], ICR_INIT);
    }
    wake_bsp(r, r->park_page);
    delay_us(r->pmtimer_port, 10000);
}

HIDDEN i32 ho_stop_cpus(const struct so_handoff_req *r)
{
    if (!req_ok(r))
        return -1;
    u64 f = irq_save();
    u64 old = read_cr3();
    build_identity(r->scratch);
    write_cr3(r->scratch);
    stop_cpus(r);
    write_cr3(old);
    irq_restore(f);
    return 0;
}

HIDDEN i32 ho_start_partition(const struct so_handoff_req *r)
{
    if (!req_ok(r))
        return -1;
    u64 f = irq_save();
    u64 old = read_cr3();
    build_identity(r->scratch);
    write_cr3(r->scratch);

    i32 rc = 0;
    u64 entry = r->entry;
    if (!(r->flags & SO_HANDOFF_F_NO_COPY))
        entry = load_elf(r);
    if (entry == 0) {
        rc = -2;
        goto out;
    }
    build_identity(r->part_base + SO_PART_PT_OFFSET);

    struct so_bootinfo *bi = (void *)(r->part_base + SO_PART_BOOTINFO_OFFSET);
    memset(bi, 0, sizeof(*bi));
    bi->magic = SO_BOOTINFO_MAGIC;
    bi->kernel = r->kernel;
    bi->generation = r->generation;
    bi->reason = r->reason;
    bi->starter = r->starter;
    bi->ptable = r->ptable;
    bi->part_base = r->part_base;
    bi->part_size = r->part_size;
    bi->ncpus = r->ncpus;
    for (u32 i = 0; i < r->ncpus; i++)
        bi->apic_ids[i] = r->apic_ids[i];

    u8 *t = (u8 *)r->tramp_page;
    memset(t, 0, 4096);
    memcpy(t, ho_tramp_start, (u64)(ho_tramp_end - ho_tramp_start));
    u64 *gdt = (u64 *)(t + TP_GDT);
    gdt[0] = 0;
    gdt[1] = 0x00CF9A000000FFFFull; /* 0x08: 32-bit code */
    gdt[2] = 0x00CF92000000FFFFull; /* 0x10: data */
    gdt[3] = 0x00AF9A000000FFFFull; /* 0x18: 64-bit code */
    *(u16 *)(t + TP_GDTR) = 31;
    *(u32 *)(t + TP_GDTR + 2) = (u32)(r->tramp_page + TP_GDT);
    *(u32 *)(t + TP_FAR32) = (u32)(r->tramp_page + (u64)(ho_tramp_code32 - ho_tramp_start));
    *(u16 *)(t + TP_FAR32 + 4) = 0x08;
    *(u32 *)(t + TP_FAR64) = (u32)(r->tramp_page + (u64)(ho_tramp_code64 - ho_tramp_start));
    *(u16 *)(t + TP_FAR64 + 4) = 0x18;
    *(u32 *)(t + TP_CR3) = (u32)(r->part_base + SO_PART_PT_OFFSET);
    *(u64 *)(t + TP_ENTRY) = entry;
    *(u64 *)(t + TP_BOOTINFO) = (u64)bi;
    *(u64 *)(t + TP_STACKS) = r->part_base + SO_PART_STACKS_OFFSET;
    *(u64 *)(t + TP_STACK_SIZE) = SO_PART_STACK_SIZE;
    *(u32 *)(t + TP_NCPUS) = r->ncpus;
    for (u32 i = 0; i < r->ncpus; i++)
        *(u32 *)(t + TP_APIC_IDS + 4 * i) = r->apic_ids[i];
    volatile u32 *started = (volatile u32 *)(t + TP_STARTED);
    *started = 0;
    __asm__ volatile("mfence" ::: "memory");

    for (u32 i = 0; i < r->ncpus; i++) {
        if (r->apic_ids[i] == r->bsp_apic)
            set_warm_reset(r->tramp_page);
        icr_send(r->apic_ids[i], ICR_INIT);
    }
    wake_bsp(r, r->tramp_page);
    delay_us(r->pmtimer_port, 10000);
    for (int round = 0; round < 2; round++) {
        for (u32 i = 0; i < r->ncpus; i++)
            if (r->apic_ids[i] != r->bsp_apic)
                icr_send(r->apic_ids[i], ICR_SIPI | (u32)(r->tramp_page >> 12));
        delay_us(r->pmtimer_port, 1000);
    }
    /* up to 10 s: a restarted BSP goes through the firmware's warm-reset path,
       which takes seconds under TCG on a loaded host */
    for (u32 waited = 0; *started < r->ncpus && waited < 10000; waited++)
        delay_us(r->pmtimer_port, 1000);
    rc = (i32)*started;
out:
    write_cr3(old);
    irq_restore(f);
    return rc;
}
