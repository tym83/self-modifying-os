/* The model inference library of the kernels (design 6.0, 6.11): a small
 * transformer runner on top of ggml's CPU code, with no threads, no files
 * and no hosted runtime. The kernel gives it the GGUF bytes (already in
 * memory and checked against tools/models.lock) and one work region; all
 * tables, the KV cache and the compute buffers live in that region.
 *
 * The kernel supplies: memcpy, memset, memmove, memcmp, strlen and the
 * other C functions ggml calls (each kernel has its own freestanding set),
 * plus infer_yield(), called between graph nodes' batches so the kernel can
 * account for time. */
#ifndef SELFOS_INFER_H
#define SELFOS_INFER_H
#include <stddef.h>
#include <stdint.h>
#include <math.h>
#include "ggml.h"

void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
int strcmp(const char *, const char *);

enum { GGUF_U8, GGUF_I8, GGUF_U16, GGUF_I16, GGUF_U32, GGUF_I32, GGUF_F32, GGUF_BOOL, GGUF_STRING, GGUF_ARRAY,
       GGUF_U64, GGUF_I64, GGUF_F64 };
#define GGUF_MAX_KV 96
#define GGUF_MAX_TENSORS 1024
#define INFER_MAX_LAYERS 64

struct gguf_str { uint64_t len; const char *p; };
struct gguf_kv {
    struct gguf_str key;
    uint32_t type, arr_type;
    uint64_t num, arr_n;
    struct gguf_str str;
    const uint8_t *arr;
};
struct gguf_tensor { struct gguf_str name; int64_t ne[4]; uint32_t type; uint64_t offset; };
struct gguf {
    const uint8_t *base;
    uint64_t size, pos, data, n_kv, n_tensors;
    struct gguf_kv kv[GGUF_MAX_KV];
    struct gguf_tensor tensors[GGUF_MAX_TENSORS];
};
int gguf_open(struct gguf *g, const void *base, uint64_t size);
const struct gguf_kv *gguf_find(const struct gguf *g, const char *key);
const struct gguf_tensor *gguf_tensor(const struct gguf *g, const char *name);
int gguf_u32(const struct gguf *g, const char *key, uint32_t *out);
int gguf_f32(const struct gguf *g, const char *key, float *out);
int gguf_str(const struct gguf *g, const char *key, struct gguf_str *out);
struct gguf_str gguf_next_str(const uint8_t **cursor);

struct strent { const char *p; uint32_t n; int32_t value; };
struct strtab { struct strent *e; uint32_t cap; };
enum { PRE_GPT2, PRE_LLAMA3, PRE_QWEN2 };
struct tokenizer {
    int pre, add_bos;
    uint32_t n_vocab;
    int32_t bos, eos, eot;
    struct gguf_str *text;
    uint8_t *special;
    struct strtab vocab, merges;
    char bchar[256][2];
    uint8_t blen[256];
    int16_t unbyte[512];
    char *scratch;
};

enum { ARCH_LLAMA, ARCH_QWEN2, ARCH_QWEN3, ARCH_GRANITE, ARCH_SMOLLM3 };
struct layer {
    struct ggml_tensor *attn_norm, *wq, *wk, *wv, *wo, *bq, *bk, *bv, *q_norm, *k_norm;
    struct ggml_tensor *ffn_norm, *gate, *up, *down;
    int nope;          /* no rotary positions in this layer (SmolLM3) */
};
struct infer {
    struct gguf g;
    struct tokenizer tok;
    uint8_t *arena;
    uint64_t arena_used, arena_size;
    int arch, n_layer, n_embd, n_head, n_head_kv, head_dim, n_ff, n_ctx, n_rot, rope_mode;
    float rope_base, eps, embd_scale, resid_scale, attn_scale, logit_scale;
    struct ggml_context *wctx, *kvctx;
    struct ggml_tensor *tok_embd, *out_norm, *output, *rope_freqs;
    struct layer l[INFER_MAX_LAYERS];
    struct ggml_tensor *kc[INFER_MAX_LAYERS], *vc[INFER_MAX_LAYERS];
    uint8_t *compute;
    uint64_t compute_size;
    int n_past;
    int32_t *hist;     /* the tokens whose keys and values the cache holds */
    int32_t next;      /* the choice after the last evaluation */
    uint64_t evals, tokens_in, tokens_out;
    int stop_block;    /* infer_generate stops after the first closed ``` block */
    /* 0: greedy decoding; otherwise the temperature in thousandths, and the
       next token is drawn from the INFER_TOP_K most likely ones with the
       generator below, seeded per answer: the same seed gives the same text */
    uint32_t temp_milli;
    uint64_t rng;
};
#define INFER_TOP_K 40

void *arena(struct infer *m, uint64_t n);
int tok_load(struct infer *m);
int tok_encode(struct infer *m, const char *s, uint64_t n, int32_t *out, int cap);
int tok_decode(struct infer *m, int32_t id, char *out, int cap);

/* the kernel's hooks */
int infer_yield(void);   /* nonzero: stop the generation now */
uint64_t infer_time_ns(void);
void infer_log(const char *text, size_t n);
__attribute__((noreturn)) void infer_abort(const char *why);
void infer_heap(void *base, uint64_t size); /* where ggml's malloc takes memory */

/* load: 0 or a negative reason; the GGUF stays where it is and must stay */
int infer_load(struct infer *m, const void *gguf, uint64_t size, void *work, uint64_t work_size, int n_ctx);
/* the chat template of the model's family around one system and one user text */
int infer_chat(struct infer *m, const char *system, const char *user, char *out, int cap);
/* generate from a prompt (already in the chat template) at most max_tokens;
 * returns the number of bytes written to out, or a negative reason. The
 * cache keeps the tokens of the previous call: a prompt that starts with
 * them is evaluated only from where it differs. */
int infer_generate(struct infer *m, const char *prompt, int max_tokens, char *out, int cap);
/* greedy decoding (temp_milli 0) or sampling at temp_milli / 1000 from seed */
void infer_sampling(struct infer *m, uint32_t temp_milli, uint64_t seed);
#endif
