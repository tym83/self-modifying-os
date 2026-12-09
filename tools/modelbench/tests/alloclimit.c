#include "types.h"
static u32 runs[65536];
static u64 page_base;
static u32 page_count, pages_used;
static volatile u32 pages_lock;
#include FN
int main(void)
{
    u8 *mem = aligned_alloc(4096, 5000 * 4096ul);
    page_base = (u64)(uintptr_t)mem;
    page_count = 5000;
    lock_taken = 0;
    if (page_alloc(4097)) FAIL("4097 pages must give 0");
    if (lock_taken) FAIL("lock taken for n > 4096");
    void *p = page_alloc(4096);
    if (!p || p != mem) FAIL("4096 pages must still work");
    if (page_alloc(0)) FAIL("0 pages must give 0");
    return 0;
}
