#include "types.h"
#include FN
int main(void)
{
    struct { const char *s; int r; u64 v; } c[] = {
        {"0", 0, 0}, {"ff", 0, 255}, {"0x1F", 0, 31}, {"DeadBeef", 0, 0xdeadbeef},
        {"ffffffffffffffff", 0, ~0ull}, {"0x0123456789abcdef", 0, 0x0123456789abcdefull},
        {"", -1, 0}, {"0x", -1, 0}, {"12g", -1, 0}, {" 12", -1, 0}, {"11111111111111111", -1, 0}, {"-1", -1, 0}};
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        u64 v = 77;
        int r = parse_hex(c[i].s, &v);
        if (r != c[i].r) FAIL("parse_hex(\"%s\") returned %d, want %d", c[i].s, r, c[i].r);
        if (!r && v != c[i].v) FAIL("parse_hex(\"%s\") = %llx", c[i].s, (unsigned long long)v);
    }
    return 0;
}
