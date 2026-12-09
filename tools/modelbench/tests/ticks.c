#include "types.h"
#include FN
int main(void)
{
    u64 hz[] = {1, 3, 1000, 1000000, 3579545, 1000000007ull, 2400000000ull, 10000000000ull};
    u64 t[] = {0, 1, 999, 123456789, 3579545ull * 3600, 1ull << 40, (1ull << 62) + 12345, (1ull << 63) - 1};
    for (unsigned i = 0; i < 8; i++)
        for (unsigned j = 0; j < 8; j++) {
            unsigned __int128 want = (unsigned __int128)t[j] * 1000000u / hz[i];
            if (want >> 64) continue;
            u64 got = ticks_to_us(t[j], hz[i]);
            if (got != (u64)want) FAIL("ticks_to_us(%llu, %llu) = %llu, want %llu", (unsigned long long)t[j],
                                       (unsigned long long)hz[i], (unsigned long long)got, (unsigned long long)want);
        }
    return 0;
}
