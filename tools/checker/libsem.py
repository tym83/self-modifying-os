"""The behaviour of the small C library a kernel carries for wasm3.

A model may rewrite one of these functions to make it faster; the result
must stay the same. The invariants (inv2, inv8) look at what a candidate may
touch, not at what it computes, and in scenario 15 (run 6) a memmove that
copied half of a forward move and reversed a backward one passed them,
booted, and broke wasm3's tables. This check compiles the candidate's
version of every changed library function on the stand, alone, and runs it
against a reference on fixed and seeded random inputs, overlapping moves in
both directions included.

The check is deterministic: the inputs come from a fixed seed, the program
runs under a time limit, and the reference implementations live here, not in
the candidate.
"""
import os
import re
import subprocess
import tempfile

# kernel directory -> library file whose functions are checked
LIBRARIES = {"kernels/time": "kernels/time/wasm_lib.c"}

PRELUDE = r"""
typedef unsigned long usize; typedef unsigned long long u64; typedef unsigned int u32;
typedef unsigned short u16; typedef unsigned char u8; typedef long long i64; typedef int i32;
void *memcpy(void *, const void *, usize); void *memset(void *, int, usize);
int memcmp(const void *, const void *, usize); usize strlen(const char *);
"""

HARNESS = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned long usize;
FUNCDECL
static unsigned long long rng = 0x5eed5eed12345678ull;
static unsigned rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (unsigned)rng; }
static int sign(int x) { return (x > 0) - (x < 0); }
static void fill(unsigned char *b, usize n, int nul) {
    for (usize i = 0; i < n; i++) b[i] = (unsigned char)(nul ? 1 + rnd() % 255 : rnd());
}
#define FAIL(...) do { printf(__VA_ARGS__); printf("\n"); return 1; } while (0)
static int ref_cmp(const char *a, const char *b, usize n) {
    for (usize i = 0; i < n; i++) { unsigned char x = a[i], y = b[i]; if (x != y) return x - y; if (!x) return 0; }
    return 0;
}
int main(void) {
    static unsigned char a[1024], b[1024], c[1024];
    for (int t = 0; t < 4000; t++) {
        usize n = t < 64 ? (usize)t : rnd() % 600;
        usize off = rnd() % 200, off2 = rnd() % 200;
        fill(a, sizeof a, 0);
        (void)b; (void)c; (void)off2; (void)ref_cmp; (void)sign;
        BODY
    }
    printf("ok\n");
    return 0;
}
"""

# name -> (declaration, test body). Each body runs once per iteration with
# n, off, off2 and the buffers a, b, c; FAIL names the first wrong case.
TESTS = {
    "memmove": ("void *cand(void *, const void *, usize);", r"""
        memcpy(b, a, sizeof a); memmove(c, a, sizeof a);
        memmove(c + off, c + off2, n);           /* reference on c */
        void *r = cand(b + off, b + off2, n);    /* candidate on b, same overlap */
        if (r != b + off) FAIL("memmove returns %p, not dst", r);
        if (memcmp(b, c, sizeof a)) FAIL("memmove(dst+%lu, src+%lu, %lu) differs from the reference", off, off2, n);
    """),
    "memcpy": ("void *cand(void *, const void *, usize);", r"""
        memcpy(b, a + 512, sizeof a - 512); memcpy(c, b, sizeof a);
        memcpy(c + off, a + off2, n);
        void *r = cand(b + off, a + off2, n);
        if (r != b + off) FAIL("memcpy returns %p, not dst", r);
        if (memcmp(b, c, sizeof a)) FAIL("memcpy(dst+%lu, src+%lu, %lu) differs from the reference", off, off2, n);
    """),
    "memset": ("void *cand(void *, int, usize);", r"""
        int v = (int)rnd(); memcpy(b, a, sizeof a); memcpy(c, a, sizeof a);
        memset(c + off, v, n);
        void *r = cand(b + off, v, n);
        if (r != b + off) FAIL("memset returns %p, not dst", r);
        if (memcmp(b, c, sizeof a)) FAIL("memset(dst+%lu, %d, %lu) differs from the reference", off, v, n);
    """),
    "memcmp": ("int cand(const void *, const void *, usize);", r"""
        memcpy(b, a, sizeof a);
        if (n && t % 3) b[off + rnd() % n] ^= (unsigned char)(1 + rnd() % 255);
        int want = sign(memcmp(a + off, b + off, n)), got = sign(cand(a + off, b + off, n));
        if (want != got) FAIL("memcmp of %lu bytes gives sign %d, the reference %d", n, got, want);
    """),
    "strlen": ("usize cand(const char *);", r"""
        fill(b, sizeof b, 1); b[off + n] = 0;
        usize got = cand((const char *)b + off);
        if (got != n) FAIL("strlen of a %lu-byte string gives %lu", n, got);
    """),
    "strcmp": ("int cand(const char *, const char *);", r"""
        fill(b, sizeof b, 1); b[n] = 0; memcpy(c, b, n + 1);
        if (t % 4 == 1 && n) c[rnd() % n] = (unsigned char)(1 + rnd() % 255);
        if (t % 4 == 2) c[n * (rnd() % 2)] = 0;
        if (t % 4 == 3 && n) b[rnd() % n] = (unsigned char)(128 + rnd() % 128);
        int want = sign(ref_cmp((char *)b, (char *)c, (usize)-1)), got = sign(cand((char *)b, (char *)c));
        if (want != got) FAIL("strcmp of %lu-byte strings gives sign %d, the reference %d", n, got, want);
    """),
    "strncmp": ("int cand(const char *, const char *, usize);", r"""
        fill(b, sizeof b, 1); b[n] = 0; memcpy(c, b, n + 1);
        if (t % 3 == 1 && n) c[rnd() % n] = (unsigned char)(1 + rnd() % 255);
        if (t % 3 == 2) c[n * (rnd() % 2)] = 0;
        usize m = rnd() % (n + 2);
        int want = sign(ref_cmp((char *)b, (char *)c, m)), got = sign(cand((char *)b, (char *)c, m));
        if (want != got) FAIL("strncmp(%lu) of %lu-byte strings gives sign %d, the reference %d", m, n, got, want);
    """),
    "strchr": ("char *cand(const char *, int);", r"""
        fill(b, sizeof b, 1); b[n] = 0;
        int ch = t % 5 == 0 ? 0 : (t % 5 == 1 ? 300 + (int)(rnd() % 255) : (int)b[rnd() % (n + 1)]);
        char *want = strchr((char *)b, (char)ch), *got = cand((char *)b, ch);
        if (want != got) FAIL("strchr(%d) in a %lu-byte string gives offset %ld, the reference %ld", ch, n,
                              got ? (long)(got - (char *)b) : -1L, want ? (long)(want - (char *)b) : -1L);
    """),
    "strcpy": ("char *cand(char *, const char *);", r"""
        fill(a, sizeof a, 1); a[n] = 0; memset(b, 0x55, sizeof b); memset(c, 0x55, sizeof c);
        strcpy((char *)c + off, (char *)a);
        char *r = cand((char *)b + off, (char *)a);
        if (r != (char *)b + off) FAIL("strcpy returns %p, not dst", r);
        if (memcmp(b, c, sizeof b)) FAIL("strcpy of a %lu-byte string differs from the reference", n);
    """),
}


def _compile(cc, out, sources, flags):
    p = subprocess.run([cc, "-std=gnu11", "-w", "-o", out] + flags + sources,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    return p.returncode, p.stdout[-300:]


def check_unit(name, text, cc="cc", timeout=20):
    """None when the candidate's NAME behaves as the reference, or the reason."""
    decl, body = TESTS[name]
    with tempfile.TemporaryDirectory() as t:
        unit = os.path.join(t, "unit.c")
        # the candidate's function alone, under another name, so that the
        # harness and the reference use the host's library
        renamed = re.sub(r"\b%s\b" % re.escape(name), "cand", text)
        open(unit, "w").write(PRELUDE + renamed + "\n")
        harness = os.path.join(t, "harness.c")
        open(harness, "w").write(HARNESS.replace("FUNCDECL", decl).replace("BODY", body))
        exe = os.path.join(t, "run")
        rc, log = _compile(cc, exe, [harness, unit], ["-O1", "-fno-builtin"])
        if rc:
            return f"{name} does not compile alone on the stand: {log.strip()[-160:]}"
        try:
            p = subprocess.run([exe], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            return f"{name} does not finish within {timeout} s on the behaviour tests"
        out = p.stdout.strip().splitlines()
        if p.returncode or not out or out[-1] != "ok":
            return (out[-1] if out else f"{name} crashed (status {p.returncode})")[:200]
    return None


def check(changed_units, candidate_units):
    """Run the behaviour tests of every changed library function.

    changed_units: [(kernel dir, name)]; candidate_units: {(kernel dir, name): text}.
    Returns (lines, reason or None)."""
    lines = []
    for kdir, name in changed_units:
        if kdir not in LIBRARIES or name not in TESTS:
            continue
        text = candidate_units.get((kdir, name))
        if text is None:
            return lines, f"library behaviour: the candidate removes {name} from {LIBRARIES[kdir]}"
        why = check_unit(name, text)
        if why:
            return lines, f"library behaviour: {why}"
        lines.append(f"lib {name} ok: same results as the reference on 4000 cases")
    return lines, None
