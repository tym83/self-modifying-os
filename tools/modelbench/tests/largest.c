#include "types.h"
static u32 runs[65536];
static u32 page_count;
static volatile u32 pages_lock;
#include FN
int main(void)
{
    page_count = 100;
    if (pages_largest_free_run() != 100) FAIL("empty: %u", pages_largest_free_run());
    runs[0] = 3; runs[1] = runs[2] = 0xffffffffu;
    runs[10] = 1;
    runs[50] = 2; runs[51] = 0xffffffffu;
    /* free: 3..9 (7), 11..49 (39), 52..99 (48) */
    lock_taken = 0;
    u32 got = pages_largest_free_run();
    if (got != 48) FAIL("largest run %u, want 48", got);
    if (!lock_taken || lock_depth) FAIL("pages_lock not held and released");
    runs[99] = 1; /* 52..98 (47), beyond page_count ignored */
    runs[150] = 0;
    if (pages_largest_free_run() != 47) FAIL("largest run %u, want 47", pages_largest_free_run());
    page_count = 0;
    if (pages_largest_free_run() != 0) FAIL("no pages: %u", pages_largest_free_run());
    return 0;
}
