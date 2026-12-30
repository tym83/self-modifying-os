/* The transformer of the Llama, Qwen 2, Qwen 3, Granite and SmolLM3
 * families on ggml's CPU graph: RMS norm, rotary positions (SmolLM3 leaves
 * them out of every fourth layer), grouped-query attention
 * with a KV cache, SwiGLU, greedy decoding or seeded top-k sampling. One
 * thread. */
#include "infer.h"
#include "ggml-cpu.h"

#ifndef BATCH
#define BATCH 16
#endif

void *arena(struct infer *m, uint64_t n)
{
    uint64_t at = (m->arena_used + 63) & ~63ull;
    if (at + n > m->arena_size) return 0;
    m->arena_used = at + n;
    void *p = m->arena + at;
    memset(p, 0, n);
    return p;
}

static int key(char *buf, const char *arch, const char *rest)
{
    int n = 0;
    while (*arch) buf[n++] = *arch++;
    while (*rest) buf[n++] = *rest++;
    buf[n] = 0;
    return n;
}

static struct ggml_tensor *weight(struct infer *m, const char *name, int need)
{
    const struct gguf_tensor *t = gguf_tensor(&m->g, name);
    if (!t) return need ? (struct ggml_tensor *)-1 : 0;
    int nd = 4;
    while (nd > 1 && t->ne[nd - 1] == 1) nd--;
    struct ggml_tensor *w = ggml_new_tensor(m->wctx, (enum ggml_type)t->type, nd, t->ne);
    w->data = (void *)(m->g.base + m->g.data + t->offset);
    if (m->g.data + t->offset + ggml_nbytes(w) > m->g.size) return (struct ggml_tensor *)-1;
    return w;
}

static void layer_name(char *buf, int l, const char *what)
{
    char *p = buf;
    const char *s = "blk.";
    while (*s) *p++ = *s++;
    if (l >= 10) *p++ = (char)('0' + l / 10);
    *p++ = (char)('0' + l % 10);
    *p++ = '.';
    while (*what) *p++ = *what++;
    *p = 0;
}

int infer_load(struct infer *m, const void *gguf, uint64_t size, void *work, uint64_t work_size, int n_ctx)
{
    memset(m, 0, sizeof *m);
    if (gguf_open(&m->g, gguf, size)) return -1;
    m->arena = work;
    m->arena_size = work_size;
    struct gguf_str a;
    if (gguf_str(&m->g, "general.architecture", &a) || a.len > 16) return -2;
    char arch[17], k[96];
    memcpy(arch, a.p, a.len);
    arch[a.len] = 0;
    if (!strcmp(arch, "llama")) m->arch = ARCH_LLAMA;
    else if (!strcmp(arch, "qwen2")) m->arch = ARCH_QWEN2;
    else if (!strcmp(arch, "qwen3")) m->arch = ARCH_QWEN3;
    else if (!strcmp(arch, "granite")) m->arch = ARCH_GRANITE;
    else if (!strcmp(arch, "smollm3")) m->arch = ARCH_SMOLLM3;
    else return -3;
    uint32_t v;
    float f;
#define U(field, name) do { key(k, arch, name); if (gguf_u32(&m->g, k, &v)) return -4; m->field = (int)v; } while (0)
    U(n_layer, ".block_count");
    U(n_embd, ".embedding_length");
    U(n_head, ".attention.head_count");
    U(n_ff, ".feed_forward_length");
    m->n_head_kv = m->n_head;
    key(k, arch, ".attention.head_count_kv");
    if (!gguf_u32(&m->g, k, &v)) m->n_head_kv = (int)v;
    m->head_dim = m->n_embd / m->n_head;
    key(k, arch, ".attention.key_length");
    if (!gguf_u32(&m->g, k, &v)) m->head_dim = (int)v;
    m->n_rot = m->head_dim;
    key(k, arch, ".rope.dimension_count");
    if (!gguf_u32(&m->g, k, &v)) m->n_rot = (int)v;
    m->rope_base = 10000.0f;
    key(k, arch, ".rope.freq_base");
    if (!gguf_f32(&m->g, k, &f)) m->rope_base = f;
    m->eps = 1e-5f;
    key(k, arch, ".attention.layer_norm_rms_epsilon");
    if (!gguf_f32(&m->g, k, &f)) m->eps = f;
    m->embd_scale = m->resid_scale = 1.0f;
    m->attn_scale = 1.0f / sqrtf((float)m->head_dim);
    m->logit_scale = 1.0f;
    if (m->arch == ARCH_GRANITE) {
        key(k, arch, ".embedding_scale");
        if (!gguf_f32(&m->g, k, &f)) m->embd_scale = f;
        key(k, arch, ".residual_scale");
        if (!gguf_f32(&m->g, k, &f)) m->resid_scale = f;
        key(k, arch, ".attention.scale");
        if (!gguf_f32(&m->g, k, &f)) m->attn_scale = f;
        key(k, arch, ".logit_scale");
        if (!gguf_f32(&m->g, k, &f)) m->logit_scale = f;
    }
#undef U
    m->rope_mode = (m->arch == ARCH_QWEN2 || m->arch == ARCH_QWEN3) ? GGML_ROPE_TYPE_NEOX : GGML_ROPE_TYPE_NORMAL;
    if (m->n_layer > INFER_MAX_LAYERS || m->n_head % m->n_head_kv) return -5;
    m->n_ctx = n_ctx;
    if (tok_load(m)) return -6;

    /* the weights: tensors over the GGUF bytes */
    uint64_t wsize = (m->g.n_tensors + 8) * ggml_tensor_overhead();
    struct ggml_init_params wp = {wsize, arena(m, wsize), true};
    if (!wp.mem_buffer || !(m->wctx = ggml_init(wp))) return -7;
#define W(dst, name, need) do { dst = weight(m, name, need); if (dst == (struct ggml_tensor *)-1) return -8; } while (0)
    W(m->tok_embd, "token_embd.weight", 1);
    W(m->out_norm, "output_norm.weight", 1);
    W(m->output, "output.weight", 0);
    if (!m->output) m->output = m->tok_embd;
    W(m->rope_freqs, "rope_freqs.weight", 0);
    for (int l = 0; l < m->n_layer; l++) {
        struct layer *L = &m->l[l];
        char n[64];
#define LW(field, what, need) do { layer_name(n, l, what); W(L->field, n, need); } while (0)
        LW(attn_norm, "attn_norm.weight", 1);
        LW(wq, "attn_q.weight", 1);
        LW(wk, "attn_k.weight", 1);
        LW(wv, "attn_v.weight", 1);
        LW(wo, "attn_output.weight", 1);
        LW(bq, "attn_q.bias", 0);
        LW(bk, "attn_k.bias", 0);
        LW(bv, "attn_v.bias", 0);
        LW(q_norm, "attn_q_norm.weight", 0);
        LW(k_norm, "attn_k_norm.weight", 0);
        LW(ffn_norm, "ffn_norm.weight", 1);
        LW(gate, "ffn_gate.weight", 1);
        LW(up, "ffn_up.weight", 1);
        LW(down, "ffn_down.weight", 1);
#undef LW
        /* SmolLM3 has no rotary positions in layers 3, 7, 11, ... (NoPE),
           as llama.cpp's smollm3 model sets n_no_rope_layer_step = 4 */
        L->nope = m->arch == ARCH_SMOLLM3 && (l + 1) % 4 == 0;
    }
#undef W

    /* the KV cache */
    int n_embd_kv = m->head_dim * m->n_head_kv;
    uint64_t kvsize = 2ull * m->n_layer * ((uint64_t)n_embd_kv * n_ctx * 4 + ggml_tensor_overhead()) + 4096;
    struct ggml_init_params kp = {kvsize, arena(m, kvsize), false};
    if (!kp.mem_buffer || !(m->kvctx = ggml_init(kp))) return -9;
    for (int l = 0; l < m->n_layer; l++) {
        m->kc[l] = ggml_new_tensor_2d(m->kvctx, GGML_TYPE_F32, n_embd_kv, n_ctx);
        m->vc[l] = ggml_new_tensor_2d(m->kvctx, GGML_TYPE_F32, n_embd_kv, n_ctx);
    }
    /* the rest is the compute buffer of one batch */
    if (!(m->hist = arena(m, (uint64_t)n_ctx * sizeof(int32_t)))) return -12;
    m->n_past = 0;
    m->compute_size = m->arena_size - ((m->arena_used + 4095) & ~4095ull) - 4096;
    if ((int64_t)m->compute_size < (64ll << 20)) return -10;
    m->compute = arena(m, m->compute_size);
    ggml_cpu_init();
    return m->compute ? 0 : -11;
}

static struct ggml_tensor *norm(struct ggml_context *c, struct ggml_tensor *x, struct ggml_tensor *w, float eps)
{
    return ggml_mul(c, ggml_rms_norm(c, x, eps), w);
}

static struct ggml_tensor *lin(struct ggml_context *c, struct ggml_tensor *w, struct ggml_tensor *b, struct ggml_tensor *x)
{
    struct ggml_tensor *y = ggml_mul_mat(c, w, x);
    return b ? ggml_add(c, y, b) : y;
}

void infer_sampling(struct infer *m, uint32_t temp_milli, uint64_t seed)
{
    m->temp_milli = temp_milli;
    m->rng = seed ? seed : 0x9E3779B97F4A7C15ull;
}

/* xorshift64*: small, and the same on every build of the runner */
static uint64_t rnd(struct infer *m)
{
    uint64_t x = m->rng;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    m->rng = x;
    return x * 0x2545F4914F6CDD1Dull;
}

/* the next token from the logits: the most likely one, or with a
 * temperature a draw from the INFER_TOP_K most likely ones. Greedy decoding
 * gave a small model the same answer to every candidate of a round that
 * only differed in its constraint line (scenario 15). */
static int32_t choose(struct infer *m, const float *lg, int n)
{
    int best = 0;
    for (int i = 1; i < n; i++)
        if (lg[i] > lg[best]) best = i;
    if (!m->temp_milli) return best;
    int top[INFER_TOP_K], k = 0;
    for (int i = 0; i < n; i++) {
        if (k == INFER_TOP_K && lg[i] <= lg[top[k - 1]]) continue;
        int j = k < INFER_TOP_K ? k++ : k - 1;
        while (j > 0 && lg[top[j - 1]] < lg[i]) { top[j] = top[j - 1]; j--; }
        top[j] = i;
    }
    float w[INFER_TOP_K], sum = 0.0f, t = (float)m->temp_milli / 1000.0f;
    for (int i = 0; i < k; i++) sum += w[i] = expf((lg[top[i]] - lg[best]) / t);
    float r = (float)(rnd(m) >> 40) / (float)(1ull << 24) * sum;
    for (int i = 0; i < k; i++) {
        if (r < w[i]) return top[i];
        r -= w[i];
    }
    return top[k - 1];
}

/* evaluate n tokens at positions n_past.. and leave the choice for the
 * last one in m->next */
static int eval(struct infer *m, const int32_t *toks, int n)
{
    if (m->n_past + n > m->n_ctx) return -1;
    struct ggml_init_params cp = {m->compute_size, m->compute, false};
    struct ggml_context *c = ggml_init(cp);
    if (!c) return -2;
    int hd = m->head_dim, nh = m->n_head, nkv_h = m->n_head_kv, n_kv = m->n_past + n;
    int n_embd_kv = hd * nkv_h;
    struct ggml_tensor *ids = ggml_new_tensor_1d(c, GGML_TYPE_I32, n);
    struct ggml_tensor *pos = ggml_new_tensor_1d(c, GGML_TYPE_I32, n);
    struct ggml_tensor *mask = ggml_new_tensor_2d(c, GGML_TYPE_F32, n_kv, n);
    for (int i = 0; i < n; i++) {
        ((int32_t *)ids->data)[i] = toks[i];
        ((int32_t *)pos->data)[i] = m->n_past + i;
        float *row = (float *)mask->data + (int64_t)i * n_kv;
        for (int j = 0; j < n_kv; j++) row[j] = j <= m->n_past + i ? 0.0f : -INFINITY;
    }
    struct ggml_cgraph *gf = ggml_new_graph_custom(c, 8192, false);
    struct ggml_tensor *x = ggml_get_rows(c, m->tok_embd, ids);
    if (m->embd_scale != 1.0f) x = ggml_scale(c, x, m->embd_scale);
    for (int l = 0; l < m->n_layer; l++) {
        struct layer *L = &m->l[l];
        struct ggml_tensor *h = norm(c, x, L->attn_norm, m->eps);
        struct ggml_tensor *q = ggml_reshape_3d(c, lin(c, L->wq, L->bq, h), hd, nh, n);
        struct ggml_tensor *k = ggml_reshape_3d(c, lin(c, L->wk, L->bk, h), hd, nkv_h, n);
        struct ggml_tensor *v = lin(c, L->wv, L->bv, h);
        if (L->q_norm) q = norm(c, q, L->q_norm, m->eps);
        if (L->k_norm) k = norm(c, k, L->k_norm, m->eps);
        if (!L->nope) {
            q = ggml_rope_ext(c, q, pos, m->rope_freqs, m->n_rot, m->rope_mode, 0, m->rope_base, 1.0f, 0.0f, 1.0f,
                              32.0f, 1.0f);
            k = ggml_rope_ext(c, k, pos, m->rope_freqs, m->n_rot, m->rope_mode, 0, m->rope_base, 1.0f, 0.0f, 1.0f,
                              32.0f, 1.0f);
        }
        size_t row = (size_t)n_embd_kv * sizeof(float);
        ggml_build_forward_expand(gf, ggml_cpy(c, k, ggml_view_1d(c, m->kc[l], (int64_t)n * n_embd_kv,
                                                                    (size_t)m->n_past * row)));
        ggml_build_forward_expand(gf, ggml_cpy(c, v, ggml_view_1d(c, m->vc[l], (int64_t)n * n_embd_kv,
                                                                    (size_t)m->n_past * row)));
        struct ggml_tensor *K = ggml_view_3d(c, m->kc[l], hd, nkv_h, n_kv, hd * sizeof(float), row, 0);
        struct ggml_tensor *V = ggml_view_3d(c, m->vc[l], hd, nkv_h, n_kv, hd * sizeof(float), row, 0);
        K = ggml_permute(c, K, 0, 2, 1, 3);                 /* [hd, n_kv, nkv_h] */
        V = ggml_cont(c, ggml_permute(c, V, 1, 2, 0, 3));   /* [n_kv, hd, nkv_h] */
        struct ggml_tensor *Q = ggml_permute(c, q, 0, 2, 1, 3); /* [hd, n, nh] */
        struct ggml_tensor *kq = ggml_mul_mat(c, K, Q);        /* [n_kv, n, nh] */
        kq = ggml_soft_max_ext(c, kq, mask, m->attn_scale, 0.0f);
        struct ggml_tensor *o = ggml_mul_mat(c, V, kq);        /* [hd, n, nh] */
        o = ggml_cont(c, ggml_permute(c, o, 0, 2, 1, 3));      /* [hd, nh, n] */
        o = lin(c, L->wo, 0, ggml_reshape_2d(c, o, hd * nh, n));
        if (m->resid_scale != 1.0f) o = ggml_scale(c, o, m->resid_scale);
        x = ggml_add(c, x, o);
        h = norm(c, x, L->ffn_norm, m->eps);
        struct ggml_tensor *g = ggml_silu(c, ggml_mul_mat(c, L->gate, h));
        struct ggml_tensor *f = ggml_mul_mat(c, L->down, ggml_mul(c, g, ggml_mul_mat(c, L->up, h)));
        if (m->resid_scale != 1.0f) f = ggml_scale(c, f, m->resid_scale);
        x = ggml_add(c, x, f);
    }
    struct ggml_tensor *last = ggml_view_2d(c, x, m->n_embd, 1, x->nb[1], (size_t)(n - 1) * x->nb[1]);
    struct ggml_tensor *logits = ggml_mul_mat(c, m->output, norm(c, last, m->out_norm, m->eps));
    ggml_build_forward_expand(gf, logits);
    enum ggml_status st = ggml_graph_compute_with_ctx(c, gf, 1);
    if (st != GGML_STATUS_SUCCESS) { ggml_free(c); return -3; }
    m->next = choose(m, logits->data, (int)logits->ne[0]);
    m->n_past += n;
    m->evals++;
    ggml_free(c);
    return 0;
}

int infer_chat(struct infer *m, const char *system, const char *user, char *out, int cap)
{
    const char *parts[8];
    int np = 0;
    if (m->arch == ARCH_LLAMA && m->tok.pre == PRE_LLAMA3) {
        parts[np++] = "<|start_header_id|>system<|end_header_id|>\n\n";
        parts[np++] = system;
        parts[np++] = "<|eot_id|><|start_header_id|>user<|end_header_id|>\n\n";
        parts[np++] = user;
        parts[np++] = "<|eot_id|><|start_header_id|>assistant<|end_header_id|>\n\n";
    } else if (m->arch == ARCH_GRANITE) {
        parts[np++] = "<|start_of_role|>system<|end_of_role|>";
        parts[np++] = system;
        parts[np++] = "<|end_of_text|>\n<|start_of_role|>user<|end_of_role|>";
        parts[np++] = user;
        parts[np++] = "<|end_of_text|>\n<|start_of_role|>assistant<|end_of_role|>";
    } else if (m->arch == ARCH_SMOLLM3) {
        /* the GGUF's template with reasoning off (/no_think), as llama.cpp
           renders it: a metadata header, the system text, no <|im_end|>
           after it (the template writes one only when tools are given), and
           the empty thought block before the answer. The template writes
           today's date; the kernels have no calendar, so the date is fixed. */
        parts[np++] = "<|im_start|>system\n## Metadata\n\nKnowledge Cutoff Date: June 2025\n"
                      "Today Date: 01 January 2027\nReasoning Mode: /no_think\n\n## Custom Instructions\n\n";
        parts[np++] = system;
        parts[np++] = "\n\n<|im_start|>user\n";
        parts[np++] = user;
        parts[np++] = "<|im_end|>\n<|im_start|>assistant\n<think>\n\n</think>\n";
    } else { /* ChatML: Qwen, SmolLM2 */
        parts[np++] = "<|im_start|>system\n";
        parts[np++] = system;
        parts[np++] = "<|im_end|>\n<|im_start|>user\n";
        parts[np++] = user;
        parts[np++] = m->arch == ARCH_QWEN3 ? "<|im_end|>\n<|im_start|>assistant\n<think>\n\n</think>\n\n"
                                            : "<|im_end|>\n<|im_start|>assistant\n";
    }
    int n = 0;
    for (int i = 0; i < np; i++) {
        int l = (int)strlen(parts[i]);
        if (n + l + 1 > cap) return -1;
        memcpy(out + n, parts[i], (size_t)l);
        n += l;
    }
    out[n] = 0;
    return n;
}

/* Where a small model starts to repeat itself inside the first fenced
   block (or in the answer, while it has no fence): the start of a top-level form beginning with "(def" that equals an
   earlier one of the block, or -1. SmolLM2 1.7B wrote the same defun
   fourteen times until the token limit (scenario 15); the first copy is the
   answer, and the time of the rest is saved. */
static int repeated_form(const char *out, int len)
{
    int i = 0;
    while (i + 2 < len && !(out[i] == '`' && out[i + 1] == '`' && out[i + 2] == '`')) i++;
    if (i + 2 >= len) i = 0; /* no fence (yet): the answer is the code */
    else while (i < len && out[i] != '\n') i++;
    int fs[32], fe[32], nf = 0, depth = 0, start = -1;
    for (; i < len; i++) {
        char ch = out[i];
        if (ch == '`' && depth == 0) break;
        if (ch == ';') { while (i < len && out[i] != '\n') i++; continue; }
        if (ch == '"') { i++; while (i < len && out[i] != '"') { if (out[i] == '\\') i++; i++; } continue; }
        if (ch == '(') { if (depth++ == 0) start = i; }
        else if (ch == ')' && depth > 0 && --depth == 0 && start >= 0) {
            int n = i + 1 - start;
            if (n > 5 && out[start + 1] == 'd' && out[start + 2] == 'e' && out[start + 3] == 'f') {
                for (int k = 0; k < nf; k++)
                    if (fe[k] - fs[k] == n && !memcmp(out + fs[k], out + start, (size_t)n)) return start;
                if (nf < 32) { fs[nf] = start; fe[nf] = i + 1; nf++; }
            }
            start = -1;
        }
    }
    return -1;
}

static int is_stop(struct infer *m, int32_t t)
{
    if (t == m->tok.eos || t == m->tok.eot) return 1;
    /* every control token ends the answer (<|im_end|>, <|eot_id|>, ...) */
    return m->tok.special[t];
}

int infer_generate(struct infer *m, const char *prompt, int max_tokens, char *out, int cap)
{
    int32_t *toks = (int32_t *)(m->compute + m->compute_size) - 4096;
    /* the token list sits at the end of the compute buffer; keep it out of the graphs */
    uint64_t keep = m->compute_size;
    m->compute_size -= 4096 * sizeof(int32_t);
    int n = tok_encode(m, prompt, strlen(prompt), toks, 4096);
    int rc = 0, len = 0;
    if (n <= 0 || n + max_tokens > m->n_ctx) { m->n_past = 0; rc = -20; goto done; }
    /* reuse the cached prefix; at least the last prompt token is evaluated */
    int same = 0;
    while (same < m->n_past && same < n - 1 && m->hist[same] == toks[same]) same++;
    m->n_past = same;
    for (int i = same; i < n; i += BATCH) {
        if (infer_yield()) { m->n_past = 0; rc = -21; goto done; }
        int b = n - i < BATCH ? n - i : BATCH;
        memcpy(m->hist + i, toks + i, (size_t)b * sizeof(int32_t));
        if ((rc = eval(m, toks + i, b))) { m->n_past = 0; goto done; }
    }
    m->tokens_in += (uint64_t)(n - same);
    for (int i = 0; i < max_tokens; i++) {
        int32_t t = m->next;
        if (is_stop(m, t)) break;
        len += tok_decode(m, t, out + len, cap - 1 - len);
        m->tokens_out++;
        if (len >= cap - 1 || infer_yield()) break;
        if (m->stop_block) {
            /* the kernels read only the first fenced block of an answer:
               stop once it is closed */
            out[len] = 0;
            int fences = 0;
            for (int k = 0; k + 2 < len; k++)
                if (out[k] == '`' && out[k + 1] == '`' && out[k + 2] == '`') { fences++; k += 2; }
            if (fences >= 2) break;
            int cut = repeated_form(out, len);
            if (cut >= 0) {
                len = cut;
                break;
            }
        }
        m->hist[m->n_past] = t;
        if ((rc = eval(m, &t, 1))) { m->n_past = 0; goto done; }
    }
    out[len] = 0;
    rc = len;
done:
    m->compute_size = keep;
    return rc;
}
