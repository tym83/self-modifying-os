/* Page ownership and clocks remain with the Lisp kernel. */
#include "platform_api_vmcore.h"
struct graph_services *graph_host;
struct block { size_t length; uint64_t magic; };
int bh_platform_init(void) { return graph_host ? 0 : -1; }
void bh_platform_destroy(void) { }
void *os_malloc(unsigned size)
{
    struct block *b = graph_host->pages(((uint64_t)size + sizeof *b + 4095) / 4096);
    if (!b) return NULL;
    b->length = size; b->magic = 0x57414d52424c4f43ull;
    return b + 1;
}
void os_free(void *p)
{
    if (!p) return;
    struct block *b = (struct block *)p - 1;
    if (b->magic != 0x57414d52424c4f43ull) abort();
    b->magic = 0;
    if (graph_host->release(b)) abort();
}
void *os_realloc(void *p, unsigned size)
{
    if (!p) return os_malloc(size);
    if (!size) { os_free(p); return NULL; }
    struct block *old = (struct block *)p - 1;
    void *q = os_malloc(size);
    if (q) { memcpy(q, p, size < old->length ? size : old->length); os_free(p); }
    return q;
}
int os_vprintf(const char *fmt, va_list ap)
{
    char text[512]; int n = vsnprintf(text, sizeof text, fmt, ap);
    graph_host->write(text, strlen(text));
    return n;
}
int os_printf(const char *fmt, ...)
{ va_list ap; va_start(ap, fmt); int n = os_vprintf(fmt, ap); va_end(ap); return n; }
uint64 os_time_get_boot_us(void) { return graph_host->clock_ns() / 1000; }
uint64 os_time_thread_cputime_us(void) { return os_time_get_boot_us(); }
korp_tid os_self_thread(void) { return graph_host->cpu() + 1; }
uint8 *os_thread_get_stack_boundary(void) { return (uint8 *)graph_host->stack_bottom[graph_host->cpu()]; }
int os_mutex_init(korp_mutex *m) { *m = 0; return 0; }
int os_mutex_destroy(korp_mutex *m) { return *m ? -1 : 0; }
int os_mutex_lock(korp_mutex *m)
{ while (__atomic_exchange_n(m, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("pause"); return 0; }
int os_mutex_unlock(korp_mutex *m) { __atomic_store_n(m, 0, __ATOMIC_RELEASE); return 0; }
