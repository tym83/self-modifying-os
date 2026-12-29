/* time: descriptor tables, page tables from the partition table, handoff calls. */
#include "kernel.h"

/* ---- handoff entry table ---- */
#define HO(off, type) ((type)(handoff_blob + (off)))
void ho_lapic_enable(void) { HO(SO_HANDOFF_FN_LAPIC_ENABLE, void (*)(void))(); }
u32 ho_lapic_id(void) { return HO(SO_HANDOFF_FN_LAPIC_ID, u32(*)(void))(); }
void ho_lapic_eoi(void) { HO(SO_HANDOFF_FN_LAPIC_EOI, void (*)(void))(); }
void ho_lapic_timer(u32 v, u32 c, u32 p) { HO(SO_HANDOFF_FN_LAPIC_TIMER, void (*)(u32, u32, u32))(v, c, p); }
u32 ho_lapic_timer_count(void) { return HO(SO_HANDOFF_FN_LAPIC_TIMER_COUNT, u32(*)(void))(); }
i32 ho_send_ipi(u32 a, u32 v) { return HO(SO_HANDOFF_FN_SEND_IPI, i32(*)(u32, u32))(a, v); }
i32 ho_stop_cpus(const struct so_handoff_req *r)
{
    return HO(SO_HANDOFF_FN_STOP_CPUS, i32(*)(const struct so_handoff_req *))(r);
}
i32 ho_start_partition(const struct so_handoff_req *r)
{
    return HO(SO_HANDOFF_FN_START_PARTITION, i32(*)(const struct so_handoff_req *))(r);
}

/* ---- GDT and IDT ---- */
static const u64 gdt[3] = {0, 0x00AF9A000000FFFFull, 0x00CF92000000FFFFull};
struct __attribute__((packed)) dtr {
    u16 limit;
    u64 base;
};
struct idt_gate {
    u16 off0, sel;
    u8 ist, attr;
    u16 off1;
    u32 off2, zero;
};
static struct idt_gate idt[256];
extern const u64 isr_table[256];
struct cpu_counters cpu_ctr[2];

int cpu_slot(void)
{
    u32 id = ho_lapic_id();
    return id == ptable->parts[SO_KERNEL_TIME].apic_ids[0] ? 0 : 1;
}

void arch_cpu_init(void)
{
    /* Enable SSE2 and x87 with nearest-even rounding and gradual underflow. */
    __asm__ volatile("mov %%cr0, %%rax; and $-13, %%rax; or $2, %%rax; mov %%rax, %%cr0;"
                     "mov %%cr4, %%rax; or $0x600, %%rax; mov %%rax, %%cr4; fninit" ::: "rax", "memory");
    u32 mxcsr = 0x1f80;
    __asm__ volatile("ldmxcsr %0" :: "m"(mxcsr));
    struct dtr g = {sizeof gdt - 1, (u64)gdt};
    __asm__ volatile("lgdt %0\n"
                     "pushq $0x08\n"
                     "leaq 1f(%%rip), %%rax\n"
                     "pushq %%rax\n"
                     "lretq\n"
                     "1: movw $0x10, %%ax\n"
                     "movw %%ax, %%ds\n movw %%ax, %%es\n movw %%ax, %%ss\n"
                     "xorl %%eax, %%eax\n movw %%ax, %%fs\n movw %%ax, %%gs\n" ::"m"(g)
                     : "rax", "memory");
    if (idt[0].sel == 0) {
        for (int i = 0; i < 256; i++) {
            u64 a = isr_table[i];
            idt[i] = (struct idt_gate){(u16)a, 0x08, 0, 0x8E, (u16)(a >> 16), (u32)(a >> 32), 0};
        }
    }
    struct dtr d = {sizeof idt - 1, (u64)idt};
    __asm__ volatile("lidt %0" ::"m"(d));
}

struct frame {
    u64 r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax;
    u64 vec, err, rip, cs, rflags, rsp, ss;
};

void isr_dispatch(struct frame *f)
{
    if (f->vec < 32) {
        u64 cr2;
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
        kprintf("EXCEPTION kernel=time vec=%lu err=%lx rip=%lx cr2=%lx rsp=%lx\n", f->vec, f->err, f->rip, cr2,
                f->rsp);
        halt_forever();
    }
    if (f->vec == SO_VEC_SPURIOUS)
        return;
    int s = cpu_slot();
    if (f->vec == SO_VEC_TIMER) {
        cpu_ctr[s].timer++;
        /* Liveness stays visible while the executor is inside a module call or
           replay, but only while its main loop has taken its heartbeat step
           within WEDGE_TICKS ticks (spec section 3). */
        if (s == 0 && cpu_ctr[s].timer % SO_TICK_HZ == 0 &&
            cpu_ctr[s].timer - heartbeat_step_tick <= SO_WEDGE_TICKS) {
            volatile struct so_status *status = (void *)SO_STATUS_BASE;
            status->beat++;
        }
    } else if (f->vec == SO_VEC_LETTER)
        cpu_ctr[s].letter_ipi++;
    else if (f->vec == SO_VEC_WAKE)
        cpu_ctr[s].wake_ipi++;
    ho_lapic_eoi();
}

/* ---- page tables, derived from the partition table ---- */
static u64 pool_next = TIME_PT_POOL;
static u64 pml4;

static u64 pt_alloc(void)
{
    if (pool_next >= TIME_PT_POOL_END)
        panic("page-table pool exhausted");
    u64 p = pool_next;
    pool_next += 4096;
    memset((void *)p, 0, 4096);
    return p;
}

static u64 *pt_next(u64 *table, unsigned idx)
{
    if (!(table[idx] & 1))
        table[idx] = pt_alloc() | 3;
    return (u64 *)(table[idx] & 0x000FFFFFFFFFF000ull);
}

#define PTE_W 2ull
#define PTE_UC 0x18ull

static void map_2m(u64 pa, u64 flags)
{
    u64 *pdpt = pt_next((u64 *)pml4, (pa >> 39) & 511);
    u64 *pd = pt_next(pdpt, (pa >> 30) & 511);
    pd[(pa >> 21) & 511] = pa | 0x81 | flags;
}

static void map_4k(u64 pa, u64 flags)
{
    u64 *pdpt = pt_next((u64 *)pml4, (pa >> 39) & 511);
    u64 *pd = pt_next(pdpt, (pa >> 30) & 511);
    u64 *pt = pt_next(pd, (pa >> 21) & 511);
    pt[(pa >> 12) & 511] = pa | 1 | flags;
}

void paging_build(const struct so_ptable *t, u8 self)
{
    pool_next = TIME_PT_POOL;
    pml4 = pt_alloc();
    const struct so_partition *p = &t->parts[self];
    for (u64 a = p->base; a < p->base + p->size; a += 0x200000)
        map_2m(a, PTE_W);
    for (unsigned i = 0; i < t->nregion; i++) {
        const struct so_region *r = &t->regions[i];
        int w = r->writer == self || r->writer == SO_KERNEL_ALL;
        int rd = w || (r->readers & (1u << self));
        if (r->type == SO_REGION_PTABLE)
            w = t->leader == self;
        /* the model slot is mapped by its holder while it holds it
           (shared/machine/models.h), with 2 MiB pages */
        if (!rd || r->type == SO_REGION_MODEL)
            continue;
        u64 flags = (w ? PTE_W : 0) | (r->type == SO_REGION_LAPIC || r->type == SO_REGION_DEVICE ? PTE_UC : 0);
        for (u64 a = r->base; a < r->base + r->size; a += 4096)
            map_4k(a, flags);
    }
}

/* The lineage disk registers become writable for a new owner. */
void paging_make_writable(u64 base, u64 size)
{
    for (u64 a = base & ~0xFFFull; a < base + size; a += 4096) {
        map_4k(a, PTE_W | PTE_UC);
        __asm__ volatile("invlpg (%0)" ::"r"(a) : "memory");
    }
}

void paging_load(void)
{
    __asm__ volatile("mov %%cr0, %%rax; or $0x10000, %%rax; mov %%rax, %%cr0" ::: "rax"); /* CR0.WP */
    __asm__ volatile("mov %0, %%cr3" ::"r"(pml4) : "memory");
}

/* LAPIC timer ticks per second (divide by 16), measured with the ACPI PM timer. */
u32 lapic_calibrate(u16 pmport)
{
    ho_lapic_timer(SO_VEC_TIMER | 0x10000 /* masked */, 0xFFFFFFFFu, 0);
    u32 start = inl(pmport) & 0xFFFFFF;
    u32 c0 = ho_lapic_timer_count();
    while (((inl(pmport) - start) & 0xFFFFFF) < 3579545 / 20)
        cpu_relax();
    u32 c1 = ho_lapic_timer_count();
    ho_lapic_timer(SO_VEC_TIMER | 0x10000, 0, 0);
    return (c0 - c1) * 20;
}
