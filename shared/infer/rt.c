/* The freestanding C runtime ggml needs inside a kernel, beyond what the
 * kernel itself provides (memcpy, memset, memmove, memcmp,
 * strlen, strcmp, strncmp, vsnprintf).
 *
 * Inference runs on one CPU and ggml is asked for one thread, so the
 * thread primitives below are the single-CPU ones: a lock is never
 * contended and no second thread is ever created (ggml creates n - 1
 * workers, here none). Mathematics comes from musl (tools/build-infer.sh).
 *
 * infer_log, infer_abort and infer_time_ns are the model CPU's (worker.c). */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

/* the kernel's allocator, used only before infer_heap() names a heap
   (the stand's host build); the kernels link without one */
__attribute__((weak)) void *malloc(size_t);
__attribute__((weak)) void free(void *);
void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);
size_t strlen(const char *);
int vsnprintf(char *, size_t, const char *, va_list);
void infer_log(const char *text, size_t n);
__attribute__((noreturn)) void infer_abort(const char *why);
uint64_t infer_time_ns(void);

/* ---- memory: ggml is compiled with malloc, calloc, realloc, free and
 * posix_memalign renamed to infer_*, so all of its memory passes here and
 * every block carries its raw allocation and size just below it.
 *
 * In a kernel the memory comes from a heap inside the model region, named
 * by infer_heap(), and never from the kernel's own allocator: the model CPU
 * runs beside the kernel's CPUs and shares no lock with them. The heap is a
 * free list in address order, first fit, merging neighbours on free. */
struct chunk { size_t size; struct chunk *next; };  /* size includes the header */
static struct chunk *heap_free;
static int heap_set;

void infer_heap(void *base, uint64_t size)
{
    uintptr_t b = ((uintptr_t)base + 63) & ~(uintptr_t)63;
    heap_free = (struct chunk *)b;
    heap_free->size = (size - (b - (uintptr_t)base)) & ~(size_t)63;
    heap_free->next = 0;
    heap_set = 1;
}

static void *heap_alloc(size_t n)
{
    n = (n + sizeof(struct chunk) + 63) & ~(size_t)63;
    for (struct chunk **pp = &heap_free; *pp; pp = &(*pp)->next) {
        struct chunk *c = *pp;
        if (c->size < n) continue;
        if (c->size - n >= 128) {
            struct chunk *rest = (struct chunk *)((uint8_t *)c + n);
            rest->size = c->size - n;
            rest->next = c->next;
            *pp = rest;
            c->size = n;
        } else {
            *pp = c->next;
        }
        return c + 1;
    }
    return 0;
}

static void heap_release(void *p)
{
    struct chunk *c = (struct chunk *)p - 1, **pp = &heap_free;
    while (*pp && *pp < c) pp = &(*pp)->next;
    c->next = *pp;
    *pp = c;
    if (c->next && (uint8_t *)c + c->size == (uint8_t *)c->next) {
        c->size += c->next->size;
        c->next = c->next->next;
    }
    /* merge with the chunk before: find it again from the head */
    for (struct chunk *q = heap_free; q && q != c; q = q->next)
        if (q->next == c && (uint8_t *)q + q->size == (uint8_t *)c) {
            q->size += c->size;
            q->next = c->next;
            break;
        }
}

static void *raw_alloc(size_t n)
{
    if (heap_set) return heap_alloc(n);
    return malloc ? malloc(n) : 0;
}

static void raw_free(void *p)
{
    if (heap_set) heap_release(p);
    else if (free) free(p);
}

struct block { void *raw; size_t n; };
int infer_posix_memalign(void **out, size_t align, size_t n)
{
    if (align < 64) align = 64;
    uint8_t *raw = raw_alloc(n + align + sizeof(struct block));
    if (!raw) return 12;
    uintptr_t p = ((uintptr_t)raw + sizeof(struct block) + align - 1) & ~(uintptr_t)(align - 1);
    ((struct block *)p)[-1] = (struct block){raw, n};
    *out = (void *)p;
    return 0;
}
void *infer_malloc(size_t n)
{
    void *p;
    return infer_posix_memalign(&p, 64, n) ? 0 : p;
}
void infer_free(void *p)
{
    if (p) raw_free(((struct block *)p)[-1].raw);
}
void *infer_calloc(size_t n, size_t sz)
{
    if (sz && n > (size_t)-1 / sz) return 0;
    void *p = infer_malloc(n * sz);
    if (p) memset(p, 0, n * sz);
    return p;
}
void *infer_realloc(void *p, size_t n)
{
    if (!p) return infer_malloc(n);
    void *q = infer_malloc(n);
    if (!q) return 0;
    size_t old = ((struct block *)p)[-1].n;
    memcpy(q, p, old < n ? old : n);
    infer_free(p);
    return q;
}
void *infer_aligned_alloc(size_t align, size_t n)
{
    void *p;
    return infer_posix_memalign(&p, align, n) ? 0 : p;
}

/* ---- strings the kernels don't have */
__attribute__((weak)) char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
__attribute__((weak)) char *strstr(const char *h, const char *n)
{
    size_t l = strlen(n);
    for (; *h; h++) {
        size_t i = 0;
        while (i < l && h[i] == n[i]) i++;
        if (i == l) return (char *)h;
    }
    return l ? 0 : (char *)h;
}
__attribute__((weak)) char *strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = infer_malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

/* ---- output: everything goes to the kernel's console */
typedef struct selfos_file { int fd; } FILE;
static FILE files[2] = {{1}, {2}};
FILE *stdout = &files[0], *stderr = &files[1];
int vfprintf(FILE *f, const char *fmt, va_list ap)
{
    (void)f;
    char buf[512];
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    infer_log(buf, n < (int)sizeof buf ? (size_t)n : sizeof buf - 1);
    return n;
}
int fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}
__attribute__((weak)) int printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return n;
}
__attribute__((weak)) int snprintf(char *d, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(d, n, fmt, ap);
    va_end(ap);
    return r;
}
int fputs(const char *s, FILE *f) { (void)f; infer_log(s, strlen(s)); return 0; }
int puts(const char *s) { infer_log(s, strlen(s)); infer_log("\n", 1); return 0; }
int fputc(int c, FILE *f) { (void)f; char ch = (char)c; infer_log(&ch, 1); return c; }
int putchar(int c) { return fputc(c, stdout); }
int fflush(FILE *f) { (void)f; return 0; }
size_t fwrite(const void *p, size_t sz, size_t n, FILE *f) { (void)f; infer_log(p, sz * n); return n; }

/* ---- the process */
__attribute__((weak, noreturn)) void abort(void) { infer_abort("abort"); }
__attribute__((noreturn)) void exit(int code) { (void)code; infer_abort("exit"); }
__attribute__((noreturn)) void __assert_fail(const char *a, const char *f, unsigned l, const char *fn)
{
    (void)f; (void)l; (void)fn;
    infer_abort(a);
}
char *getenv(const char *name) { (void)name; return 0; }
static int err_no;
int *__errno_location(void) { return &err_no; }

/* ---- time */
struct timespec_ { int64_t tv_sec, tv_nsec; };
int clock_gettime(int clk, struct timespec_ *ts)
{
    (void)clk;
    uint64_t ns = infer_time_ns();
    ts->tv_sec = (int64_t)(ns / 1000000000u);
    ts->tv_nsec = (int64_t)(ns % 1000000000u);
    return 0;
}
long sysconf(int name) { (void)name; return 1; }
int sched_yield(void) { return 0; }
int usleep(unsigned us) { (void)us; return 0; }

/* ---- one CPU: locks are never contended, no thread is ever started */
int pthread_create(void *t, const void *a, void *(*fn)(void *), void *arg)
{
    (void)t; (void)a; (void)fn; (void)arg;
    infer_abort("ggml asked for a thread");
}
int pthread_join(unsigned long t, void **r) { (void)t; (void)r; return 0; }
int pthread_mutex_init(void *m, const void *a) { (void)m; (void)a; return 0; }
int pthread_mutex_destroy(void *m) { (void)m; return 0; }
int pthread_mutex_lock(void *m) { (void)m; return 0; }
int pthread_mutex_unlock(void *m) { (void)m; return 0; }
int pthread_cond_init(void *c, const void *a) { (void)c; (void)a; return 0; }
int pthread_cond_destroy(void *c) { (void)c; return 0; }
int pthread_cond_broadcast(void *c) { (void)c; return 0; }
int pthread_cond_signal(void *c) { (void)c; return 0; }
int pthread_cond_wait(void *c, void *m)
{
    (void)c; (void)m;
    infer_abort("ggml waits for another thread");
}

/* ---- sorting (ggml sorts a few small arrays) */
/* log2 without musl's table (tools/build-infer.sh): exact for powers of
   two, which is what ggml asks (the ALiBi head count of soft_max) */
double frexp(double, int *);
double log(double);
double log2(double x)
{
    int e;
    double m = frexp(x, &e); /* x = m * 2^e, m in [0.5, 1) */
    return (double)(e - 1) + log(2.0 * m) * 1.4426950408889634;
}

__attribute__((weak)) void qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    uint8_t *a = base, tmp[256];
    if (sz > sizeof tmp) infer_abort("qsort element too large");
    for (size_t i = 1; i < n; i++)
        for (size_t j = i; j > 0 && cmp(a + (j - 1) * sz, a + j * sz) > 0; j--) {
            memcpy(tmp, a + j * sz, sz);
            memcpy(a + j * sz, a + (j - 1) * sz, sz);
            memcpy(a + (j - 1) * sz, tmp, sz);
        }
}

/* ---- the parts of ggml's CPU backend that belong to its backend registry:
 * a kernel has no extra buffer types (weights stay where the GGUF lies), and
 * one CPU needs no critical section */
struct ggml_compute_params;
struct ggml_tensor;
_Bool ggml_cpu_extra_compute_forward(struct ggml_compute_params *p, struct ggml_tensor *op)
{
    (void)p; (void)op;
    return 0;
}
_Bool ggml_cpu_extra_work_size(int n, const struct ggml_tensor *op, size_t *size)
{
    (void)n; (void)op; (void)size;
    return 0;
}
/* the tiled matrix product (ggml-cpu/tiled) is switched off, as
 * GGML_CPU_TILED_MM=0 does in a hosted build: it initialises itself through
 * std::call_once, which needs thread-local storage the kernels don't set up */
_Bool ggml_compute_forward_mul_mat_tiled(const struct ggml_compute_params *p, struct ggml_tensor *dst)
{
    (void)p; (void)dst;
    return 0;
}
_Bool ggml_compute_forward_mul_mat_id_tiled(const struct ggml_compute_params *p, struct ggml_tensor *dst)
{
    (void)p; (void)dst;
    return 0;
}
size_t ggml_tiled_wdata_size(int nth, const struct ggml_tensor *dst)
{
    (void)nth; (void)dst;
    return 0;
}
void ggml_critical_section_start(void) {}
void ggml_critical_section_end(void) {}

/* ---- numbers from text (ggml reads its switches with atoi, which glibc's
 * headers turn into __isoc23_strtol) */
long strtol(const char *s, char **end, int base)
{
    while (*s == ' ' || *s == '\t') s++;
    int neg = *s == '-';
    if (*s == '-' || *s == '+') s++;
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] | 32) == 'x') { s += 2; base = 16; }
    if (!base) base = *s == '0' ? 8 : 10;
    long v = 0;
    for (;; s++) {
        int d = *s >= '0' && *s <= '9' ? *s - '0' : (*s | 32) >= 'a' && (*s | 32) <= 'z' ? (*s | 32) - 'a' + 10 : 99;
        if (d >= base) break;
        v = v * base + d;
    }
    if (end) *end = (char *)s;
    return neg ? -v : v;
}
long __isoc23_strtol(const char *s, char **end, int base) { return strtol(s, end, base); }
int atoi(const char *s) { return (int)strtol(s, 0, 10); }
