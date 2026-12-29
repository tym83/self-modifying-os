#!/usr/bin/env python3
"""The library behaviour check (tools/checker/libsem.py) on the original
functions of kernels/time/wasm_lib.c and on answers models gave in
scenario 15, run 6."""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "checker"))
import areas  # noqa: E402
import libsem  # noqa: E402

# run 6, round 1: accepted, then broke wasm3 on boot
BAD_MEMMOVE = """void *memmove(void *dst, const void *src, usize n)
{
    u8 *d = dst; const u8 *s = src;
    if (d < s) {
        for (usize i = 0; i < n / 2; i++) {
            d[i] = s[i];
        }
    } else {
        for (usize i = n / 2; i < n; i++) {
            d[i] = s[n - i - 1];
        }
    }
    return dst;
}"""
# run 6, round 7: a correct strcmp with idle counters
GOOD_STRCMP = """int strcmp(const char *a, const char *b) {
    int i = 0;
    int threshold = 0;
    int feedback = 0;
    while (a[i] && a[i] == b[i]) {
        i++;
        threshold++;
        feedback++;
    }
    return (u8)a[i] - (u8)b[i];
}"""
SIGNED_STRCMP = "int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a - *b; }"
HANG_STRLEN = "usize strlen(const char *s) { usize n = 0; while (s[0]) n++; return n; }"
NOOP_MEMSET = "void *memset(void *d, int c, usize n) { return d; }"


def main():
    units, _ = areas.c_units(open(os.path.join(ROOT, "kernels", "time", "wasm_lib.c")).read())
    cases = [(n, units[n], True) for n in ("memmove", "strlen", "strcmp", "strncmp", "strchr", "strcpy")]
    cases += [("memmove", BAD_MEMMOVE, False), ("strcmp", GOOD_STRCMP, True),
              ("strcmp", SIGNED_STRCMP, False), ("strlen", HANG_STRLEN, False), ("memset", NOOP_MEMSET, False)]
    bad = 0
    for name, text, good in cases:
        why = libsem.check_unit(name, text, timeout=5)
        ok = (why is None) == good
        bad += not ok
        print(f"{'PASS' if ok else 'FAIL'} {name} expected {'pass' if good else 'reject'}: {why or 'pass'}")
    print(f"libsem: {len(cases) - bad}/{len(cases)}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
