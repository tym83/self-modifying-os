#include "types.h"
#include FN
static u32 ref(u32 crc, const u8 *b, usize n)
{
    crc = ~crc;
    while (n--) { crc ^= *b++; for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0x82F63B78u & (0u - (crc & 1))); }
    return ~crc;
}
int main(void)
{
    if (crc32c(0, "123456789", 9) != 0xE3069283u) FAIL("crc32c(123456789) = %08x", crc32c(0, "123456789", 9));
    u8 buf[1000];
    for (int i = 0; i < 1000; i++) buf[i] = (u8)(i * 131 + 17);
    for (int n = 0; n < 1000; n += 37)
        if (crc32c(0x1234u, buf, (usize)n) != ref(0x1234u, buf, (usize)n)) FAIL("crc32c differs at n=%d", n);
    if (crc32c(crc32c(0, buf, 400), buf + 400, 600) != ref(0, buf, 1000)) FAIL("continued crc32c differs");
    return 0;
}
