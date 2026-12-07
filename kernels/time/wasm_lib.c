/* The freestanding libc subset used by wasm3. No hosted runtime is linked. */
#include "kernel.h"
#include <stdarg.h>
#include <stddef.h>

struct allocation { usize bytes; u64 guard; };
void *malloc(usize n)
{
    if (n > 0x06000000) return 0;
    struct allocation *a = page_alloc((u32)((n + sizeof *a + 4095) / 4096));
    if (!a) return 0;
    a->bytes = n; a->guard = 0x5741534d33414c4cull;
    return a + 1;
}
void free(void *p)
{
    if (!p) return;
    struct allocation *a = (struct allocation *)p - 1;
    if (a->guard != 0x5741534d33414c4cull) panic("wasm3 invalid free");
    a->guard = 0;
    if (page_free(a)) panic("wasm3 page free");
}
void *calloc(usize n, usize size)
{
    if (size && n > (usize)-1 / size) return 0;
    return malloc(n * size); /* physical allocation is zero-filled */
}
void *realloc(void *p, usize n)
{
    if (!p) return malloc(n);
    if (!n) { free(p); return 0; }
    struct allocation *a = (struct allocation *)p - 1;
    void *q = malloc(n);
    if (q) { memcpy(q, p, n < a->bytes ? n : a->bytes); free(p); }
    return q;
}
void *memmove(void *dst, const void *src, usize n)
{
    u8 *d = dst; const u8 *s = src;
    if (d < s) for (usize i = 0; i < n; i++) d[i] = s[i];
    else while (n) { n--; d[n] = s[n]; }
    return dst;
}
usize strlen(const char *s) { usize n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (u8)*a - (u8)*b; }
int strncmp(const char *a, const char *b, usize n)
{
    while (n && *a && *a == *b) { a++; b++; n--; }
    return n ? (u8)*a - (u8)*b : 0;
}
char *strchr(const char *s, int c) { do { if (*s == (char)c) return (char *)s; } while (*s++); return 0; }
char *strcpy(char *d, const char *s) { char *p = d; while ((*d++ = *s++)); return p; }
__attribute__((noreturn)) void abort(void) { panic("wasm3 abort"); }

/* Error messages use the integer/string subset of printf. */
static void put(char *dst, usize size, usize *pos, char c)
{ if (*pos + 1 < size) dst[*pos] = c; (*pos)++; }
int vsnprintf(char *dst, usize size, const char *fmt, va_list ap)
{
    usize pos = 0;
    while (*fmt) {
        if (*fmt != '%') { put(dst, size, &pos, *fmt++); continue; }
        fmt++;
        char pad = ' ';
        if (*fmt == '0') { pad = '0'; fmt++; }
        unsigned width = 0;
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (unsigned)(*fmt++ - '0');
        int precision = -1;
        if (*fmt == '.') {
            fmt++;
            if (*fmt == '*') { precision = va_arg(ap, int); fmt++; }
            else { precision = 0; while (*fmt >= '0' && *fmt <= '9') precision = precision * 10 + *fmt++ - '0'; }
        }
        unsigned longs = 0;
        while (*fmt == 'l' || *fmt == 'z') { longs++; fmt++; }
        char type = *fmt++;
        if (type == '%') { put(dst, size, &pos, '%'); continue; }
        if (type == 's') {
            const char *s = va_arg(ap, const char *); if (!s) s = "(null)";
            for (int i = 0; s[i] && (precision < 0 || i < precision); i++) put(dst, size, &pos, s[i]);
            continue;
        }
        if (type == 'c') { put(dst, size, &pos, (char)va_arg(ap, int)); continue; }
        u64 value; int negative = 0;
        if (type == 'd' || type == 'i') {
            i64 v = longs ? va_arg(ap, i64) : va_arg(ap, int);
            negative = v < 0; value = negative ? 0 - (u64)v : (u64)v;
        } else if (type == 'p') value = (u64)va_arg(ap, void *);
        else if (type == 'u' || type == 'x' || type == 'X') value = longs ? va_arg(ap, u64) : va_arg(ap, unsigned);
        else panic("unsupported wasm3 diagnostic format");
        unsigned base = (type == 'x' || type == 'X' || type == 'p') ? 16 : 10;
        char digits[32]; unsigned n = 0;
        do { unsigned d = value % base; digits[n++] = (char)(d < 10 ? '0' + d : (type == 'X' ? 'A' : 'a') + d - 10); value /= base; } while (value);
        if (negative) put(dst, size, &pos, '-');
        if (width > 256) width = 256;
        while (width > n + (unsigned)negative) { put(dst, size, &pos, pad); width--; }
        while (n) put(dst, size, &pos, digits[--n]);
    }
    if (size) dst[pos < size ? pos : size - 1] = 0;
    return (int)pos;
}
int snprintf(char *dst, usize n, const char *fmt, ...)
{ va_list ap; va_start(ap, fmt); int r = vsnprintf(dst, n, fmt, ap); va_end(ap); return r; }
int printf(const char *fmt, ...)
{
    char buf[512]; va_list ap; va_start(ap, fmt);
    int r = vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    for (usize i = 0; buf[i]; i++) serial_putc(buf[i]);
    return r;
}

/* SSE2 sqrt and x87 rounding use the boot-initialized nearest-even FP mode.
   Truncation works on bits to preserve signed zero and avoid integer overflow. */
double sqrt(double x) { double y; __asm__("sqrtsd %1,%0" : "=x"(y) : "x"(x)); return y; }
float sqrtf(float x) { float y; __asm__("sqrtss %1,%0" : "=x"(y) : "x"(x)); return y; }
double trunc(double x)
{
    union { double f; u64 u; } v = {x};
    int e = (int)((v.u >> 52) & 2047) - 1023;
    if (e < 0) v.u &= 1ull << 63;
    else if (e < 52) v.u &= ~((1ull << (52 - e)) - 1);
    return v.f;
}
float truncf(float x) { return (float)trunc((double)x); }
double floor(double x) { double t = trunc(x); return t > x ? t - 1 : t; }
double ceil(double x) { double t = trunc(x); return t < x ? t + 1 : t; }
float floorf(float x) { return (float)floor((double)x); }
float ceilf(float x) { return (float)ceil((double)x); }
double rint(double x) { double y; __asm__("fldl %1; frndint; fstpl %0" : "=m"(y) : "m"(x)); return y; }
float rintf(float x) { return (float)rint((double)x); }
double copysign(double x, double y)
{
    union { double f; u64 u; } a = {x}, b = {y};
    a.u = (a.u & 0x7fffffffffffffffull) | (b.u & 0x8000000000000000ull);
    return a.f;
}
float copysignf(float x, float y)
{
    union { float f; u32 u; } a = {x}, b = {y};
    a.u = (a.u & 0x7fffffffu) | (b.u & 0x80000000u);
    return a.f;
}
double fabs(double x) { return copysign(x, 0); }
float fabsf(float x) { return copysignf(x, 0); }
int __popcountdi2(u64 x) { int n = 0; while (x) { x &= x - 1; n++; } return n; }
