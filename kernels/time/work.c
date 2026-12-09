/* The user's work on the time kernel's console, and what the lead kernel's
   journal learns from it (design 6.9).

   Until the shell of milestone 4, the user's requests are console lines:

     work frames N KB      video editing: N frames of KB KiB, each copied,
                           checksummed and cleared
     work compile N        compilation: N source blocks of 4 KiB hashed, with
                           a page taken and given back per block
     object put TEXT       a user object with the text TEXT
     doc TEXT              a document the system found online
     journal off | on      "don't record what I do" and its reverse
     condense              condense the journal into tasks now (the lead
                           kernel does it once an hour on its own)

   Each request is timed with the TSC, per phase, and the time goes to the
   console and, through the machinery, into the lead kernel's journal. The
   phases name the kernel functions the request spends its time in, so the
   journal says where the time goes. Text from objects and documents goes
   into the journal as data, never as an instruction. */
#include "kernel.h"

static inline u64 rdtsc(void)
{
    u32 lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (u64)hi << 32 | lo;
}

static u64 us_of(u64 ticks) { return ticks * 1000 / machine_tsc_per_ms(); }

static const char *word(const char *s, const char *w)
{
    while (*w)
        if (*s++ != *w++) return 0;
    return *s == ' ' || *s == 0 ? (*s ? s + 1 : s) : 0;
}

static u32 number(const char **s)
{
    u32 v = 0;
    while (**s == ' ') (*s)++;
    while (**s >= '0' && **s <= '9') v = v * 10 + (u32)(*(*s)++ - '0');
    return v;
}

/* a small formatter for the journal's text */
struct line { char b[160]; u32 n; };
static void put(struct line *l, const char *s) { while (*s && l->n < sizeof l->b - 1) l->b[l->n++] = *s++; }
static void put_u(struct line *l, u64 v)
{
    char t[24];
    int k = 0;
    do t[k++] = (char)('0' + v % 10); while ((v /= 10) && k < 24);
    while (k && l->n < sizeof l->b - 1) l->b[l->n++] = t[--k];
}

static void frames(u32 n, u32 kb)
{
    if (!n || !kb || kb > 1024) { kprintf("USER kernel=time request=frames refused: n and kb (1..1024)\n"); return; }
    u32 pages = kb / 4 ? kb / 4 : 1;
    u8 *a = page_alloc(pages), *b = page_alloc(pages);
    if (!a || !b) {
        if (a) page_free(a);
        if (b) page_free(b);
        kprintf("USER kernel=time request=frames refused: no memory\n");
        return;
    }
    usize len = (usize)kb * 1024;
    for (usize i = 0; i < len; i++) a[i] = (u8)(i * 131 + 7);
    u64 copy = 0, crc_t = 0, clear = 0, t0 = rdtsc();
    u32 crc = 0;
    for (u32 f = 0; f < n; f++) {
        u64 t = rdtsc();
        memcpy(b, a, len);
        u64 t1 = rdtsc();
        crc = crc32c(crc, b, len);
        u64 t2 = rdtsc();
        memset(a + (f & 7), (int)f, len / 2);
        u64 t3 = rdtsc();
        copy += t1 - t;
        crc_t += t2 - t1;
        clear += t3 - t2;
    }
    u64 total = rdtsc() - t0;
    page_free(a);
    page_free(b);
    kprintf("USER kernel=time request=frames n=%u kb=%u us=%lu memcpy_us=%lu crc32c_us=%lu memset_us=%lu crc=%x\n", n,
            kb, us_of(total), us_of(copy), us_of(crc_t), us_of(clear), crc);
    struct line l = {.n = 0};
    put(&l, "request=frames n=");
    put_u(&l, n);
    put(&l, " kb=");
    put_u(&l, kb);
    put(&l, " ms=");
    put_u(&l, us_of(total) / 1000);
    put(&l, " memcpy_ms=");
    put_u(&l, us_of(copy) / 1000);
    put(&l, " crc32c_ms=");
    put_u(&l, us_of(crc_t) / 1000);
    put(&l, " memset_ms=");
    put_u(&l, us_of(clear) / 1000);
    machine_observe(SO_OBS_REQUEST, l.b, l.n);
}

static void compile(u32 n)
{
    if (!n || n > 4096) { kprintf("USER kernel=time request=compile refused: n (1..4096)\n"); return; }
    u8 *src = page_alloc(1);
    if (!src) { kprintf("USER kernel=time request=compile refused: no memory\n"); return; }
    u64 hash = 0, alloc = 0, t0 = rdtsc();
    u8 h[32];
    for (u32 i = 0; i < n; i++) {
        for (u32 k = 0; k < 4096; k += 64) src[k] = (u8)(i + k);
        u64 t = rdtsc();
        sha256(src, 4096, h);
        u64 t1 = rdtsc();
        void *p = page_alloc(1 + (i & 3));
        if (p) page_free(p);
        u64 t2 = rdtsc();
        hash += t1 - t;
        alloc += t2 - t1;
    }
    u64 total = rdtsc() - t0;
    page_free(src);
    kprintf("USER kernel=time request=compile n=%u us=%lu sha256_us=%lu page_alloc_us=%lu last=%02x%02x\n", n,
            us_of(total), us_of(hash), us_of(alloc), h[0], h[1]);
    struct line l = {.n = 0};
    put(&l, "request=compile n=");
    put_u(&l, n);
    put(&l, " ms=");
    put_u(&l, us_of(total) / 1000);
    put(&l, " sha256_ms=");
    put_u(&l, us_of(hash) / 1000);
    put(&l, " page_alloc_ms=");
    put_u(&l, us_of(alloc) / 1000);
    machine_observe(SO_OBS_REQUEST, l.b, l.n);
}

static void data(const char *what, const char *text)
{
    struct line l = {.n = 0};
    put(&l, what);
    put(&l, ": ");
    put(&l, text);
    machine_observe(SO_OBS_DATA, l.b, l.n);
    kprintf("USER kernel=time %s kept, %u bytes in the journal\n", what, l.n);
}

void user_line(const char *line)
{
    const char *r;
    if ((r = word(line, "work"))) {
        const char *a;
        if ((a = word(r, "frames"))) {
            u32 n = number(&a), kb = number(&a);
            frames(n, kb);
        } else if ((a = word(r, "compile"))) {
            compile(number(&a));
        } else kprintf("USER kernel=time unknown work\n");
    } else if ((r = word(line, "object"))) {
        const char *a = word(r, "put");
        if (a) data("object", a);
    } else if ((r = word(line, "doc"))) {
        data("document", r);
    } else if ((r = word(line, "journal"))) {
        int off = word(r, "off") != 0;
        machine_observe(SO_OBS_SWITCH, off ? "off" : "on", off ? 3 : 2);
        kprintf("USER kernel=time journal %s\n", off ? "off" : "on");
    } else if (word(line, "condense")) {
        machine_condense();
    } else {
        kprintf("USER kernel=time unknown request\n");
    }
}
