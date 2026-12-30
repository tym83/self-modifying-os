/* The model CPU (docs/models.md, "Inside the kernels").
 *
 * The kernel that holds the model slot (shared/spec.md, model slot) starts
 * one more CPU in it and hands it jobs through a struct model_job in its own
 * memory. The CPU runs model_cpu_main() and nothing else: no interrupts, no
 * other work, so the kernel's own CPUs keep their heartbeat, letters and
 * protocol while a model writes. The kernel posts a job by filling it and
 * storing state = MODEL_POSTED with release ordering; the model CPU stores
 * MODEL_DONE with release ordering when the outputs are in place.
 *
 * Jobs:
 *   MODEL_OP_LOAD  read the kernel's model disk into the model region, hash
 *                  it, compare with the pin compiled in from
 *                  tools/models.lock, and load it; result 0 or a reason
 *   MODEL_OP_CHAT  system and user text through the family's chat template,
 *                  generation of at most max_tokens into out (with
 *                  stop_block, only until the first fenced block closes):
 *                  greedy with temp_milli 0, else sampled at that
 *                  temperature (thousandths) from seed
 * The CPU is stopped with INIT by the kernel when the slot is given back.
 *
 * The model CPU calls nothing in the kernel: its memory comes from a heap
 * and an arena inside the model region, its clock is the TSC at the rate the
 * kernel measured, and its log goes into the job. */
#ifndef SELFOS_INFER_WORKER_H
#define SELFOS_INFER_WORKER_H
#include <stdint.h>

enum { MODEL_IDLE = 0, MODEL_POSTED = 1, MODEL_RUNNING = 2, MODEL_DONE = 3 };
enum { MODEL_OP_LOAD = 1, MODEL_OP_CHAT = 2 };
enum {
    MODEL_ENODISK = -100, MODEL_EDISK = -101, MODEL_ESIZE = -102, MODEL_EHASH = -103, MODEL_EREGION = -104,
    MODEL_EABORT = -105      /* ggml stopped; the reason is in log */
};

struct model_job {
    volatile uint32_t state;
    uint32_t op;
    int32_t result;          /* LOAD: 0 or a reason; CHAT: bytes in out, or a reason */
    uint32_t kernel;         /* whose pin the weights must match */
    uint64_t region_base, region_size;
    uint16_t disk_bdf;       /* the kernel's model disk */
    uint16_t stop_block;     /* CHAT: stop when the answer's first fenced code block is closed */
    uint16_t pad[2];
    uint64_t disk_queue;     /* VBLK_QUEUE_BYTES of identity-mapped memory, page aligned */
    const char *system, *user;
    char *out;
    uint32_t cap, max_tokens;
    uint32_t temp_milli;     /* CHAT: 0 greedy, else the sampling temperature in thousandths */
    uint32_t pad2;
    uint64_t seed;           /* CHAT: the sampling seed */
    /* outputs and counters */
    uint8_t sha256[32];
    uint64_t load_ns, gen_ns, tokens_in, tokens_out, bytes;
    volatile uint64_t beat;  /* counts up while the CPU works; the kernel can see it is alive */
    uint64_t tsc_per_ms;     /* set by the kernel: the model CPU's clock is the TSC */
    uint32_t log_len;        /* what ggml printed, the last bytes; the kernel reports it */
    char log[252];
};

/* Runs on the model CPU; never returns. */
__attribute__((noreturn)) void model_cpu_main(struct model_job *job);
#endif
