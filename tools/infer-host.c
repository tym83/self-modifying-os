/* The stand's own check of the inference library (tools/build-infer.sh
 * host): the same freestanding objects the kernels link, run as a Linux
 * process with nothing but system calls, so their output can be compared
 * with llama.cpp built from the same pinned release.
 *
 *   infer-host MODEL.gguf tokens TEXTFILE         print the token ids
 *   infer-host MODEL.gguf raw PROMPTFILE N        greedy, prompt as is
 *   infer-host MODEL.gguf chat SYSTEMFILE USERFILE N
 *
 * Built with -nostdlib -static; no C library is linked. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include "../shared/infer/infer.h"
#include "../shared/gen/selfos.h"

static long sys(long n, long a, long b, long c, long d, long e, long f)
{
    long r;
    register long r10 __asm__("r10") = d, r8 __asm__("r8") = e, r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return r;
}
static void out(int fd, const char *p, size_t n) { while (n) { long w = sys(1, fd, (long)p, (long)n, 0, 0, 0); if (w <= 0) return; p += w; n -= (size_t)w; } }
__attribute__((noreturn)) static void quit(int code) { sys(231, code, 0, 0, 0, 0, 0); for (;;) {} }
static void *map(size_t n) { long p = sys(9, 0, (long)n, 3, 0x22, -1, 0); return p < 0 && p > -4096 ? 0 : (void *)p; }

void *memcpy(void *d, const void *s, size_t n) { uint8_t *a = d; const uint8_t *b = s; while (n--) *a++ = *b++; return d; }
void *memset(void *d, int c, size_t n) { uint8_t *a = d; while (n--) *a++ = (uint8_t)c; return d; }
void *memmove(void *d, const void *s, size_t n)
{ uint8_t *a = d; const uint8_t *b = s; if (a < b) while (n--) *a++ = *b++; else while (n) { n--; a[n] = b[n]; } return d; }
int memcmp(const void *x, const void *y, size_t n)
{ const uint8_t *a = x, *b = y; for (; n; n--, a++, b++) if (*a != *b) return *a - *b; return 0; }
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (uint8_t)*a - (uint8_t)*b; }
int strncmp(const char *a, const char *b, size_t n)
{ while (n && *a && *a == *b) { a++; b++; n--; } return n ? (uint8_t)*a - (uint8_t)*b : 0; }
char *strchr(const char *s, int c) { do { if (*s == (char)c) return (char *)s; } while (*s++); return 0; }

/* a bump heap over one large anonymous mapping */
static uint8_t *heap;
static size_t heap_used, heap_size = 1ull << 30;
void *malloc(size_t n)
{
    if (!heap && !(heap = map(heap_size))) return 0;
    size_t at = (heap_used + 15) & ~(size_t)15;
    if (at + n > heap_size) return 0;
    heap_used = at + n;
    return heap + at;
}
void free(void *p) { (void)p; }

static void put(char *d, size_t sz, size_t *pos, char c) { if (*pos + 1 < sz) d[*pos] = c; (*pos)++; }
int vsnprintf(char *d, size_t sz, const char *f, va_list ap)
{
    size_t pos = 0;
    for (; *f; f++) {
        if (*f != '%') { put(d, sz, &pos, *f); continue; }
        f++;
        while (*f == '-' || *f == '0' || (*f >= '1' && *f <= '9') || *f == '.') f++;
        int lng = 0;
        while (*f == 'l' || *f == 'z') { lng = 1; f++; }
        if (*f == 's') { const char *s = va_arg(ap, const char *); while (s && *s) put(d, sz, &pos, *s++); continue; }
        if (*f == 'c') { put(d, sz, &pos, (char)va_arg(ap, int)); continue; }
        if (*f == 'f' || *f == 'g' || *f == 'e') { (void)va_arg(ap, double); put(d, sz, &pos, '?'); continue; }
        unsigned long long v;
        int neg = 0, base = (*f == 'x' || *f == 'p') ? 16 : 10;
        if (*f == 'p') v = (uintptr_t)va_arg(ap, void *);
        else if (*f == 'd' || *f == 'i') { long long s = lng ? va_arg(ap, long long) : va_arg(ap, int); neg = s < 0; v = neg ? (unsigned long long)-s : (unsigned long long)s; }
        else v = lng ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned);
        char b[24];
        int n = 0;
        do { b[n++] = "0123456789abcdef"[v % (unsigned)base]; v /= (unsigned)base; } while (v);
        if (neg) put(d, sz, &pos, '-');
        while (n) put(d, sz, &pos, b[--n]);
    }
    if (sz) d[pos < sz ? pos : sz - 1] = 0;
    return (int)pos;
}
static void say(const char *fmt, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    out(1, b, (size_t)(n < 511 ? n : 511));
}

void infer_log(const char *t, size_t n) { out(2, t, n); }
__attribute__((noreturn)) void infer_abort(const char *why) { out(2, "abort: ", 7); out(2, why, strlen(why)); out(2, "\n", 1); quit(3); }
uint64_t infer_time_ns(void) { long ts[2]; sys(228, 1, (long)ts, 0, 0, 0, 0); return (uint64_t)ts[0] * 1000000000u + (uint64_t)ts[1]; }
int infer_yield(void) { return 0; }

static char *slurp(const char *path, size_t *size)
{
    long fd = sys(2, (long)path, 0, 0, 0, 0, 0);
    if (fd < 0) return 0;
    long end = sys(8, fd, 0, 2, 0, 0, 0);
    sys(8, fd, 0, 0, 0, 0, 0);
    char *p = map((size_t)end + 1);
    size_t got = 0;
    while (got < (size_t)end) { long r = sys(0, fd, (long)(p + got), (long)((size_t)end - got), 0, 0, 0); if (r <= 0) break; got += (size_t)r; }
    sys(3, fd, 0, 0, 0, 0, 0);
    p[got] = 0;
    *size = got;
    return p;
}
static int num(const char *s) { int v = 0; while (*s >= '0' && *s <= '9') v = v * 10 + *s++ - '0'; return v; }

static struct infer M;
int main(int argc, char **argv)
{
    if (argc < 4) { say("usage: infer-host MODEL tokens|raw|chat ... (chat SYS USER MAXT [TEMP_MILLI SEED])\n"); return 2; }
    size_t msize, tsize;
    char *model = slurp(argv[1], &msize);
    if (!model) { say("cannot read %s\n", argv[1]); return 2; }
    /* what the model slot leaves after the weights and ggml's heap
       (shared/infer/worker.c: the disk header and the weights, rounded up
       to 2 MiB, then 64 MiB of heap, in MODEL_SIZE of shared/spec.md), so a
       model that loads and answers here loads and answers in a kernel */
    size_t slot = (size_t)SO_MODEL_SIZE;
    size_t work = slot - (((size_t)SO_MODEL_DISK_DATA + msize + 0x1FFFFF) & ~(size_t)0x1FFFFF) - (64ull << 20);
    if (work > slot) { say("%s does not fit the model slot\n", argv[1]); return 2; }
    say("WORK MiB=%lu\n", (unsigned long)(work >> 20));
    uint64_t t0 = infer_time_ns();
    int rc = infer_load(&M, model, msize, map(work), work, 2048);
    if (rc) { say("load failed %d\n", rc); return 1; }
    uint64_t t1 = infer_time_ns();
    say("LOAD arch=%d layers=%d embd=%d heads=%d/%d vocab=%u ms=%lu\n", M.arch, M.n_layer, M.n_embd, M.n_head,
        M.n_head_kv, M.tok.n_vocab, (unsigned long)((t1 - t0) / 1000000));
    char *a = slurp(argv[3], &tsize);
    if (!strcmp(argv[2], "tokens")) {
        static int32_t ids[8192];
        int n = tok_encode(&M, a, tsize, ids, 8192);
        say("TOKENS %d:", n);
        for (int i = 0; i < n; i++) say(" %d", ids[i]);
        say("\n");
        return 0;
    }
    static char prompt[65536], text[65536];
    int maxt;
    if (!strcmp(argv[2], "chat")) {
        size_t us;
        char *u = slurp(argv[4], &us);
        if (infer_chat(&M, a, u, prompt, sizeof prompt) < 0) return 1;
        maxt = num(argv[5]);
        /* chat SYSTEM USER MAXT [TEMP_MILLI SEED]: sampled as a later candidate */
        if (argc > 7) infer_sampling(&M, (uint32_t)num(argv[6]), (uint64_t)num(argv[7]));
    } else {
        memcpy(prompt, a, tsize + 1);
        maxt = num(argv[4]);
    }
    uint64_t t2 = infer_time_ns();
    int n = infer_generate(&M, prompt, maxt, text, sizeof text);
    uint64_t t3 = infer_time_ns();
    if (n < 0) { say("generate failed %d\n", n); return 1; }
    if (argc > 5 && !strcmp(argv[2], "raw") && !strcmp(argv[5], "again")) {
        /* the same prompt with the cache warm must give the same text */
        static char text2[65536];
        uint64_t in = M.tokens_in;
        int n2 = infer_generate(&M, prompt, maxt, text2, sizeof text2);
        say("AGAIN in=%lu same=%s\n", (unsigned long)(M.tokens_in - in),
            n2 == n && !memcmp(text, text2, (size_t)n) ? "yes" : "no");
    }
    say("GEN in=%lu out=%lu ms=%lu\n", (unsigned long)M.tokens_in, (unsigned long)M.tokens_out,
        (unsigned long)((t3 - t2) / 1000000));
    out(1, "TEXT\n", 5);
    out(1, text, (size_t)n);
    out(1, "\nEND\n", 5);
    return 0;
}

__asm__(".globl _start\n_start:\n xor %rbp,%rbp\n mov (%rsp),%rdi\n lea 8(%rsp),%rsi\n and $-16,%rsp\n"
        " call host_main\n");
__attribute__((noreturn, used)) void host_main(int argc, char **argv) { quit(main(argc, argv)); }
