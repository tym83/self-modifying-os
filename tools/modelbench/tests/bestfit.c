#include "types.h"
static u32 runs[65536];
static u64 page_base;
static u32 page_count, pages_used;
static volatile u32 pages_lock;
static u8 *mem;
#include FN
static u32 idx(void *p) { return (u32)(((u8 *)p - mem) / 4096); }
int main(void)
{
    page_count = 64;
    mem = aligned_alloc(4096, 64 * 4096);
    memset(mem, 0x5A, 64 * 4096);
    page_base = (u64)(uintptr_t)mem;
    if (page_alloc(0) || page_alloc(65)) FAIL("n=0 or n>page_count must give 0");
    /* used: 0..9, 15..19, 22..39; free runs: 10..14 (5), 20..21 (2), 40..63 (24) */
    runs[0] = 10; for (int i = 1; i < 10; i++) runs[i] = 0xffffffffu;
    runs[15] = 5; for (int i = 16; i < 20; i++) runs[i] = 0xffffffffu;
    runs[22] = 18; for (int i = 23; i < 40; i++) runs[i] = 0xffffffffu;
    pages_used = 33;
    void *a = page_alloc(2);
    if (!a || idx(a) != 20) FAIL("2 pages: got page %d, want 20 (best fit)", a ? (int)idx(a) : -1);
    if (runs[20] != 2 || runs[21] != 0xffffffffu) FAIL("runs not marked");
    if (pages_used != 35) FAIL("pages_used %u", pages_used);
    if (mem[20 * 4096] || mem[21 * 4096 + 4095]) FAIL("pages not zeroed");
    void *b = page_alloc(3);
    if (!b || idx(b) != 10) FAIL("3 pages: got page %d, want 10", b ? (int)idx(b) : -1);
    void *c = page_alloc(6);
    if (!c || idx(c) != 40) FAIL("6 pages: got page %d, want 40", c ? (int)idx(c) : -1);
    if (page_alloc(19)) FAIL("19 pages must not fit");
    if (lock_depth) FAIL("lock left held");
    return 0;
}
