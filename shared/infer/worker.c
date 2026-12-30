/* The model CPU: see worker.h. */
#include "worker.h"
#include "infer.h"
#include "../gen/selfos.h"
#include "../machine/sha256.h"
#include "../machine/virtio-blk.h"
#include "models-lock.h"

#define CTX 2048
#define CHUNK 256u /* sectors per disk request */
#define HEAP (64ull << 20)

static struct infer model;
static int loaded;
static struct model_job *cur;

void infer_heap(void *base, uint64_t size);

static inline uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

uint64_t infer_time_ns(void)
{
    uint64_t t = rdtsc(), r = cur && cur->tsc_per_ms ? cur->tsc_per_ms : 1;
    return t / r * 1000000ull + t % r * 1000000ull / r;
}

void infer_log(const char *text, size_t n)
{
    if (!cur) return;
    for (size_t i = 0; i < n; i++) {
        if (cur->log_len == sizeof cur->log) {
            __builtin_memmove(cur->log, cur->log + 64, sizeof cur->log - 64);
            cur->log_len -= 64;
        }
        cur->log[cur->log_len++] = text[i];
    }
}

/* ggml gave up: the job ends with the reason and the CPU stops; the kernel
   sees MODEL_EABORT and gives the slot back */
__attribute__((noreturn)) void infer_abort(const char *why)
{
    if (cur) {
        infer_log("abort: ", 7);
        infer_log(why, __builtin_strlen(why));
        cur->result = MODEL_EABORT;
        __atomic_store_n(&cur->state, MODEL_DONE, __ATOMIC_RELEASE);
    }
    for (;;) __asm__ volatile("cli; hlt");
}

int infer_yield(void)
{
    if (cur) cur->beat++;
    return 0;
}

static int same32(const uint8_t *a, const uint8_t *b)
{
    int d = 0;
    for (int i = 0; i < 32; i++) d |= a[i] ^ b[i];
    return d == 0;
}

static int load(struct model_job *j)
{
    loaded = 0;
    if (j->kernel > 2) return MODEL_EREGION;
    const struct so_model_pin *pin = &so_model_pins[j->kernel];
    struct vblk v;
    if (vblk_probe(&v, j->disk_bdf) || vblk_init(&v, (void *)(uintptr_t)j->disk_queue)) return MODEL_ENODISK;
    uint8_t *base = (uint8_t *)(uintptr_t)j->region_base;
    /* request header and status live in the queue memory's spare tail */
    volatile uint8_t *hdr = (volatile uint8_t *)(uintptr_t)(j->disk_queue + VBLK_QUEUE_BYTES - 64);
    volatile uint8_t *st = hdr + 32;
    if (vblk_request(&v, 0, 0, base, 8, hdr, st)) return MODEL_EDISK;
    uint64_t magic, size;
    __builtin_memcpy(&magic, base, 8);
    __builtin_memcpy(&size, base + 8, 8);
    if (magic != SO_MODEL_DISK_MAGIC || size != pin->size) return MODEL_ESIZE;
    uint64_t total = SO_MODEL_DISK_DATA + size;
    uint64_t sectors = (total + 511) / 512;
    /* after the weights: ggml's own heap, then the model's arena */
    uint64_t heap_at = (total + 0x1FFFFF) & ~0x1FFFFFull;
    uint64_t arena_at = heap_at + HEAP;
    if (arena_at + (256ull << 20) > j->region_size) return MODEL_EREGION;
    for (uint64_t s = 8; s < sectors; s += CHUNK) {
        uint32_t n = sectors - s < CHUNK ? (uint32_t)(sectors - s) : CHUNK;
        if (vblk_request(&v, 0, s, base + s * 512, n, hdr, st)) return MODEL_EDISK;
        j->beat++;
    }
    /* the hash of what is in memory now, against the pin, never the disk's own header */
    sha256_buf(base + SO_MODEL_DISK_DATA, size, j->sha256);
    if (!same32(j->sha256, pin->sha256)) return MODEL_EHASH;
    j->bytes = size;
    infer_heap(base + heap_at, HEAP);
    int rc = infer_load(&model, base + SO_MODEL_DISK_DATA, size, base + arena_at, j->region_size - arena_at, CTX);
    if (rc) return rc;
    loaded = 1;
    return 0;
}

static int chat(struct model_job *j)
{
    if (!loaded) return MODEL_EREGION;
    static char prompt[24576];
    int n = infer_chat(&model, j->system, j->user, prompt, sizeof prompt);
    if (n < 0) return n;
    uint64_t in = model.tokens_in, out = model.tokens_out;
    model.stop_block = j->stop_block;
    infer_sampling(&model, j->temp_milli, j->seed);
    int rc = infer_generate(&model, prompt, (int)j->max_tokens, j->out, (int)j->cap);
    j->tokens_in = model.tokens_in - in;
    j->tokens_out = model.tokens_out - out;
    return rc;
}

/* The model CPU's entry. A runner built for AVX2 (x86-64-v3, the KVM stand)
   needs the AVX state on before its first vector instruction, so the entry
   is written in assembly, where no compiled code can come first: it sets
   CR4.OSXSAVE and XCR0 = x87 | SSE | AVX on this CPU, which takes no
   interrupts and runs nothing else, and goes on to the loop. */
__attribute__((noreturn)) void model_cpu_loop(struct model_job *j);
#ifdef __AVX__
__asm__(".text\n.globl model_cpu_main\nmodel_cpu_main:\n"
        "  mov %cr4, %rax\n  or $0x40000, %rax\n  mov %rax, %cr4\n"
        "  xor %ecx, %ecx\n  mov $7, %eax\n  xor %edx, %edx\n  xsetbv\n"
        "  jmp model_cpu_loop\n");
#else
__asm__(".text\n.globl model_cpu_main\nmodel_cpu_main:\n  jmp model_cpu_loop\n");
#endif

__attribute__((noreturn)) void model_cpu_loop(struct model_job *j)
{
    cur = j;
    j->log_len = 0;
    for (;;) {
        while (__atomic_load_n(&j->state, __ATOMIC_ACQUIRE) != MODEL_POSTED) __asm__ volatile("pause");
        j->state = MODEL_RUNNING;
        uint64_t t0 = infer_time_ns();
        int32_t r = j->op == MODEL_OP_LOAD ? load(j) : j->op == MODEL_OP_CHAT ? chat(j) : -22;
        uint64_t t1 = infer_time_ns();
        if (j->op == MODEL_OP_LOAD) j->load_ns = t1 - t0;
        else j->gen_ns = t1 - t0;
        j->result = r;
        __atomic_store_n(&j->state, MODEL_DONE, __ATOMIC_RELEASE);
    }
}
