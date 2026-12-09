#include "types.h"
#define memcpy k_memcpy
#include FN
#undef memcpy
int main(void)
{
    static u8 src[300], dst[300], ref[300];
    for (int i = 0; i < 300; i++) src[i] = (u8)(i * 7 + 3);
    for (int so = 0; so < 9; so++)
        for (int doff = 0; doff < 9; doff++)
            for (int n = 0; n < 130; n += (n < 20 ? 1 : 7)) {
                memset(dst, 0xAA, sizeof dst);
                memset(ref, 0xAA, sizeof ref);
                memcpy(ref + doff, src + so, (size_t)n);
                void *r = k_memcpy(dst + doff, src + so, (usize)n);
                if (r != dst + doff) FAIL("memcpy returned %p, not d", r);
                if (memcmp(dst, ref, sizeof dst)) FAIL("memcpy wrong at so=%d do=%d n=%d", so, doff, n);
            }
    return 0;
}
