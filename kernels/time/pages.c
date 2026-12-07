/* Partition-private contiguous physical pages. The journal is never recycled. */
#include "kernel.h"

extern u8 _kernel_end[];
static u32 runs[65536];
static u64 page_base;
static u32 page_count, pages_used;
static volatile u32 pages_lock;

void pages_init(void)
{
    const struct so_partition *p = &ptable->parts[SELF_ID];
    u64 start = ((u64)_kernel_end + 4095) & ~4095ull;
    u64 end = p->base + p->size;
    if (end > JOURNAL_BASE) end = JOURNAL_BASE;
    if (start < p->base + SO_PART_IMAGE_OFFSET || end <= start ||
        (end - start) / 4096 > sizeof runs / sizeof runs[0])
        panic("page allocator partition bounds");
    page_base = start;
    page_count = (u32)((end - start) / 4096);
    memset(runs, 0, sizeof runs);
    pages_used = 0;
    pages_lock = 0;
}

void *page_alloc(u32 n)
{
    if (!n || n > page_count) return 0;
    spin_lock(&pages_lock);
    u32 free_run = 0;
    for (u32 i = 0; i < page_count; i++) {
        free_run = runs[i] ? 0 : free_run + 1;
        if (free_run == n) {
            u32 first = i + 1 - n;
            runs[first] = n;
            for (u32 j = 1; j < n; j++) runs[first + j] = 0xffffffffu;
            pages_used += n;
            spin_unlock(&pages_lock);
            void *p = (void *)(page_base + (u64)first * 4096);
            memset(p, 0, (usize)n * 4096);
            return p;
        }
    }
    spin_unlock(&pages_lock);
    return 0;
}

int page_free(void *p)
{
    u64 a = (u64)p;
    if (a < page_base || (a - page_base) % 4096 ||
        (a - page_base) / 4096 >= page_count) return -1;
    u32 first = (u32)((a - page_base) / 4096);
    spin_lock(&pages_lock);
    u32 n = runs[first];
    if (!n || n == 0xffffffffu || n > page_count - first) {
        spin_unlock(&pages_lock);
        return -1;
    }
    for (u32 i = 0; i < n; i++) runs[first + i] = 0;
    pages_used -= n;
    spin_unlock(&pages_lock);
    return 0;
}

void pages_check(void)
{
    void *slots[64] = {0};
    u64 allocations = 0;
    for (u32 round = 0; round < 32; round++) {
        for (u32 i = 0; i < 64; i++) {
            u32 n = 1 + ((i * 13 + round) % 31);
            slots[i] = page_alloc(n);
            if (!slots[i]) panic("page stress allocation");
            u8 *p = slots[i];
            for (u32 j = 0; j < n; j++) {
                if (p[j * 4096]) panic("page not zeroed");
                p[j * 4096] = (u8)(i + 1);
            }
            allocations++;
        }
        for (u32 i = 0; i < 64; i++) {
            u32 k = (i * 17) % 64;
            if (*(u8 *)slots[k] != k + 1 || page_free(slots[k])) panic("page stress release");
        }
    }
    if (pages_used || page_free(slots[0]) == 0 || page_alloc(page_count + 1))
        panic("page accounting");
    kprintf("PAGES kernel=time allocations=%lu frees=%lu used=%u base=%lx end=%lx\n",
            allocations, allocations, pages_used, page_base, page_base + (u64)page_count * 4096);
}
