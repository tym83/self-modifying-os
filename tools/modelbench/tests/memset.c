#include "types.h"
#define memset k_memset
#include FN
#undef memset
int main(void)
{
    static u8 dst[300], ref[300];
    for (int off = 0; off < 9; off++)
        for (int n = 0; n < 130; n += (n < 20 ? 1 : 7)) {
            memset(dst, 0x11, sizeof dst);
            memset(ref, 0x11, sizeof ref);
            memset(ref + off, 0x1C3, (size_t)n);
            void *r = k_memset(dst + off, 0x1C3, (usize)n);
            if (r != dst + off) FAIL("memset returned %p, not d", r);
            if (memcmp(dst, ref, sizeof dst)) FAIL("memset wrong at off=%d n=%d", off, n);
        }
    return 0;
}
