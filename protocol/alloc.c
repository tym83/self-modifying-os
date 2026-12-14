/* The heap of the protocol module, in place of the Amae runtime's
 * runtime/wasm/alloc.c (see docs/briefs/m1b-amae-requests.md, request 8).
 *
 * The runtime's allocator is first fit over every block of the heap,
 * allocated ones included, so an allocation costs as many steps as there
 * are blocks; the Amae runtime copies a value whole whenever a variable
 * keeps it, and a protocol step with a few thousand live blocks spent most
 * of its hundreds of millions of instructions walking the heap. This one
 * keeps the same boundary tags (a header and a footer with the aligned size
 * and an allocation bit, free neighbours always coalesced) and threads the
 * free blocks on lists by size class, so an allocation looks only at free
 * blocks of a fitting class. It is deterministic: the same requests in the
 * same order give the same addresses in every engine and every replay, and
 * the memory limit of the start event applies exactly as before. */
#include <stddef.h>
#include <stdint.h>
#include "wasm/alloc.h"
#include "lib/mem.h"

#define ALIGN 16u
#define TAG ALIGN
#define MIN_BLOCK (3 * ALIGN)
#define CLASSES 32
#define PAGE 65536u

struct links { unsigned char *next, *prev; };

static unsigned char *heap_begin, *heap_end;
static unsigned char *bins[CLASSES];
static uint32_t limit_pages;     /* 0 until the start event gives one */
extern unsigned char __heap_base;
/* what is allocated now, its high-water mark, and the last request that
   found no room (protocol/platform.c reports them) */
static size_t live_bytes, live_blocks, peak_bytes, failed_request;
static void count_in(size_t size) {
    live_bytes += size;
    live_blocks++;
    if (live_bytes > peak_bytes) peak_bytes = live_bytes;
}

static size_t block_size(const unsigned char *p) { return *(const size_t *)p & ~(size_t)(ALIGN - 1); }
static int allocated(const unsigned char *p) { return *(const size_t *)p & 1; }
static void tag(unsigned char *p, size_t size, int used) {
    *(size_t *)p = size | (size_t)used;
    *(size_t *)(p + size - TAG) = size | (size_t)used;
}
static struct links *links(unsigned char *p) { return (struct links *)(void *)(p + TAG); }
static unsigned class_of(size_t size) {
    unsigned c = 0;
    while (size > MIN_BLOCK && c < CLASSES - 1) { size >>= 1; c++; }
    return c;
}
static void unlink_free(unsigned char *p) {
    struct links *l = links(p);
    if (l->prev) links(l->prev)->next = l->next;
    else bins[class_of(block_size(p))] = l->next;
    if (l->next) links(l->next)->prev = l->prev;
}
static void insert_free(unsigned char *p, size_t size) {
    tag(p, size, 0);
    unsigned c = class_of(size);
    links(p)->next = bins[c];
    links(p)->prev = NULL;
    if (bins[c]) links(bins[c])->prev = p;
    bins[c] = p;
}
static void release_block(unsigned char *p, size_t size) {
    if (p + size < heap_end && !allocated(p + size)) {
        unlink_free(p + size);
        size += block_size(p + size);
    }
    if (p > heap_begin && !allocated(p - TAG)) {
        size_t prev = block_size(p - TAG);
        unlink_free(p - prev);
        p -= prev;
        size += prev;
    }
    insert_free(p, size);
}
static size_t request(size_t n) {
    if (n > SIZE_MAX - 2 * TAG - (ALIGN - 1)) return 0;
    if (!n) n = 1;
    size_t r = ((n + ALIGN - 1) & ~(size_t)(ALIGN - 1)) + 2 * TAG;
    return r < MIN_BLOCK ? MIN_BLOCK : r;
}
static void *take(unsigned char *p, size_t wanted) {
    size_t size = block_size(p);
    unlink_free(p);
    if (size - wanted >= MIN_BLOCK) {
        tag(p, wanted, 1);
        insert_free(p + wanted, size - wanted);
    } else tag(p, size, 1);
    count_in(block_size(p));
    return p + TAG;
}
static void *fit(size_t wanted) {
    for (unsigned c = class_of(wanted); c < CLASSES; c++)
        for (unsigned char *p = bins[c]; p; p = links(p)->next)
            if (block_size(p) >= wanted) return take(p, wanted);
    return NULL;
}
static void heap_init(void *region, size_t size) {
    uintptr_t base = (uintptr_t)region;
    size_t skip = (size_t)(-base) & (ALIGN - 1);
    heap_begin = heap_end = NULL;
    for (unsigned c = 0; c < CLASSES; c++) bins[c] = NULL;
    if (size < skip || size - skip < MIN_BLOCK) return;
    size = (size - skip) & ~(size_t)(ALIGN - 1);
    heap_begin = (unsigned char *)region + skip;
    heap_end = heap_begin + size;
    insert_free(heap_begin, size);
}
static int extend(size_t wanted) {
    size_t pages = (wanted + PAGE - 1) / PAGE;
    size_t have = __builtin_wasm_memory_size(0);
    if (!pages || (limit_pages && pages > limit_pages - (have < limit_pages ? have : limit_pages))) return 0;
    if (__builtin_wasm_memory_grow(0, pages) == (size_t)-1) return 0;
    unsigned char *old_end = (unsigned char *)(have * PAGE);
    if (!heap_begin) {
        heap_init(&__heap_base, (size_t)(old_end + pages * PAGE - &__heap_base));
        return heap_begin != NULL;
    }
    if (old_end != heap_end) return 0;      /* the heap always ends where memory does */
    size_t add = pages * PAGE;
    tag(old_end, add, 1);
    heap_end = old_end + add;
    release_block(old_end, add);            /* coalesces with a free last block */
    return 1;
}

void wasm_alloc_limit(uint32_t pages) { limit_pages = pages; }
size_t wasm_memory_pages(void) { return __builtin_wasm_memory_size(0); }
void wasm_alloc_init(void) {
    if (heap_begin) return;
    unsigned char *end = (unsigned char *)(__builtin_wasm_memory_size(0) * PAGE);
    if (end > &__heap_base) heap_init(&__heap_base, (size_t)(end - &__heap_base));
}
void *pf_alloc(size_t n) {
    size_t wanted = request(n);
    if (!wanted) return NULL;
    for (;;) {
        void *p = fit(wanted);
        if (p) return p;
        if (!extend(wanted)) { failed_request = n; return NULL; }
    }
}
void pf_free(void *ptr) {
    if (!ptr) return;
    unsigned char *p = (unsigned char *)ptr - TAG;
    live_bytes -= block_size(p);
    live_blocks--;
    release_block(p, block_size(p));
}
void *pf_realloc(void *ptr, size_t n) {
    if (!ptr) return pf_alloc(n);
    if (!n) { pf_free(ptr); return NULL; }
    size_t wanted = request(n);
    if (!wanted) return NULL;
    unsigned char *p = (unsigned char *)ptr - TAG;
    size_t size = block_size(p);
    if (wanted <= size) {
        if (size - wanted >= MIN_BLOCK) {
            live_bytes -= size - wanted;
            tag(p, wanted, 1);
            tag(p + wanted, size - wanted, 1);
            release_block(p + wanted, size - wanted);
        }
        return ptr;
    }
    if (p + size < heap_end && !allocated(p + size) && size + block_size(p + size) >= wanted) {
        unsigned char *q = p + size;
        size_t combined = size + block_size(q);
        unlink_free(q);
        if (combined - wanted >= MIN_BLOCK) {
            tag(p, wanted, 1);
            insert_free(p + wanted, combined - wanted);
        } else tag(p, combined, 1);
        live_bytes += block_size(p) - size;
        if (live_bytes > peak_bytes) peak_bytes = live_bytes;
        return ptr;
    }
    void *next = pf_alloc(n);
    if (!next) return NULL;
    amae_memcpy(next, ptr, size - 2 * TAG);
    pf_free(ptr);
    return next;
}

/* ---- what the heap holds, for the protocol's HEAP reports (platform.c).
   Reading these changes nothing, so a report never alters a run. */
void wasm_heap_stats(size_t out[7]) {
    size_t largest = 0;
    for (unsigned c = 0; c < CLASSES; c++)
        for (unsigned char *p = bins[c]; p; p = links(p)->next)
            if (block_size(p) > largest) largest = block_size(p);
    out[0] = live_bytes;
    out[1] = live_blocks;
    out[2] = peak_bytes;
    out[3] = heap_begin ? (size_t)(heap_end - heap_begin) : 0;
    out[4] = largest;
    out[5] = failed_request;
    out[6] = limit_pages;
}
/* the next report's high-water mark starts from what is live now */
void wasm_heap_peak_reset(void) { peak_bytes = live_bytes; }
/* The bytes of the heap block that holds an allocation, 0 for a pointer
   that is not the start of a live allocation of this heap. */
size_t wasm_block_bytes(const void *ptr) {
    const unsigned char *p = (const unsigned char *)ptr;
    if (!p || p < heap_begin + TAG || p >= heap_end || ((uintptr_t)p & (ALIGN - 1))) return 0;
    p -= TAG;
    if (!allocated(p) || block_size(p) < MIN_BLOCK || p + block_size(p) > heap_end) return 0;
    return block_size(p);
}
