/* Byte-level BPE (the "gpt2" tokenizer model of GGUF), as used by the Qwen,
 * Llama 3, SmolLM and Granite families: text is split by the family's
 * pre-tokenizer, every byte of a piece becomes one printable character,
 * and the merges are applied in rank order. Special tokens written in the
 * text (<|im_start|> and the like) are matched whole first. */
#include "infer.h"

static uint64_t hash(const char *p, uint64_t n)
{
    uint64_t h = 1469598103934665603ull;
    for (uint64_t i = 0; i < n; i++) h = (h ^ (uint8_t)p[i]) * 1099511628211ull;
    return h;
}

static int ht_put(struct strtab *t, const char *p, uint32_t n, int32_t value)
{
    uint64_t h = hash(p, n);
    for (uint32_t i = 0; i < t->cap; i++) {
        struct strent *e = &t->e[(h + i) & (t->cap - 1)];
        if (!e->p) { e->p = p; e->n = n; e->value = value; return 0; }
        if (e->n == n && !memcmp(e->p, p, n)) return 0; /* keep the first */
    }
    return -1;
}

static int32_t ht_get(const struct strtab *t, const char *p, uint32_t n)
{
    uint64_t h = hash(p, n);
    for (uint32_t i = 0; i < t->cap; i++) {
        const struct strent *e = &t->e[(h + i) & (t->cap - 1)];
        if (!e->p) return -1;
        if (e->n == n && !memcmp(e->p, p, n)) return e->value;
    }
    return -1;
}

static int table(struct infer *m, struct strtab *t, uint64_t n)
{
    uint32_t cap = 1;
    while (cap < n * 2) cap <<= 1;
    t->cap = cap;
    t->e = arena(m, (uint64_t)cap * sizeof *t->e);
    return t->e ? 0 : -1;
}

/* GPT-2's map of bytes to printable characters, kept as UTF-8 */
static void byte_chars(struct infer *m)
{
    int n = 0;
    for (int i = 0; i < 512; i++) m->tok.unbyte[i] = -1;
    for (int b = 0; b < 256; b++) {
        int cp;
        if ((b >= 33 && b <= 126) || (b >= 161 && b <= 172) || (b >= 174 && b <= 255)) cp = b;
        else cp = 256 + n++;
        m->tok.unbyte[cp] = (int16_t)b;
        char *o = m->tok.bchar[b];
        if (cp < 0x80) { o[0] = (char)cp; m->tok.blen[b] = 1; }
        else { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 63)); m->tok.blen[b] = 2; }
    }
}

int tok_load(struct infer *m)
{
    struct tokenizer *tk = &m->tok;
    const struct gguf_kv *toks = gguf_find(&m->g, "tokenizer.ggml.tokens");
    const struct gguf_kv *merges = gguf_find(&m->g, "tokenizer.ggml.merges");
    const struct gguf_kv *types = gguf_find(&m->g, "tokenizer.ggml.token_type");
    struct gguf_str model, pre;
    if (!toks || toks->arr_type != GGUF_STRING || !merges || merges->arr_type != GGUF_STRING) return -1;
    if (gguf_str(&m->g, "tokenizer.ggml.model", &model) || model.len != 4 || memcmp(model.p, "gpt2", 4)) return -1;
    tk->pre = PRE_GPT2;
    if (!gguf_str(&m->g, "tokenizer.ggml.pre", &pre)) {
        if ((pre.len == 9 && !memcmp(pre.p, "llama-bpe", 9)) || (pre.len == 6 && !memcmp(pre.p, "llama3", 6)) ||
            (pre.len == 6 && !memcmp(pre.p, "refact", 6)) || (pre.len == 4 && !memcmp(pre.p, "dbrx", 4)) ||
            (pre.len == 9 && !memcmp(pre.p, "smaug-bpe", 9))) /* SmolLM3: llama.cpp splits it as Llama 3 */
            tk->pre = PRE_LLAMA3;
        else if (pre.len == 5 && !memcmp(pre.p, "qwen2", 5))
            tk->pre = PRE_QWEN2;
    }
    tk->n_vocab = (uint32_t)toks->arr_n;
    tk->text = arena(m, tk->n_vocab * sizeof *tk->text);
    tk->special = arena(m, tk->n_vocab);
    if (!tk->text || !tk->special || table(m, &tk->vocab, tk->n_vocab) || table(m, &tk->merges, merges->arr_n)) return -1;
    const uint8_t *c = toks->arr;
    for (uint32_t i = 0; i < tk->n_vocab; i++) {
        tk->text[i] = gguf_next_str(&c);
        if (ht_put(&tk->vocab, tk->text[i].p, (uint32_t)tk->text[i].len, (int32_t)i)) return -1;
        int32_t ty = 1;
        if (types && types->arr_type == GGUF_I32) memcpy(&ty, types->arr + 4 * i, 4);
        /* control (3) and user-defined (4) tokens are matched whole */
        tk->special[i] = (ty == 3 || ty == 4) && tk->text[i].len > 1;
    }
    c = merges->arr;
    for (uint64_t i = 0; i < merges->arr_n; i++) {
        struct gguf_str s = gguf_next_str(&c);
        if (ht_put(&tk->merges, s.p, (uint32_t)s.len, (int32_t)i)) return -1;
    }
    tk->scratch = arena(m, 1 << 16);
    tk->bos = tk->eos = tk->eot = -1;
    uint32_t v;
    if (!gguf_u32(&m->g, "tokenizer.ggml.bos_token_id", &v)) tk->bos = (int32_t)v;
    if (!gguf_u32(&m->g, "tokenizer.ggml.eos_token_id", &v)) tk->eos = (int32_t)v;
    if (!gguf_u32(&m->g, "tokenizer.ggml.eot_token_id", &v)) tk->eot = (int32_t)v;
    tk->add_bos = 0;
    if (!gguf_u32(&m->g, "tokenizer.ggml.add_bos_token", &v)) tk->add_bos = (int)v;
    byte_chars(m);
    return tk->scratch ? 0 : -1;
}

/* ---- character classes over UTF-8 */
static uint32_t cp_at(const char *s, uint64_t n, uint64_t i, int *len)
{
    uint8_t c = (uint8_t)s[i];
    if (c < 0x80 || i + 1 >= n) { *len = 1; return c; }
    if ((c & 0xE0) == 0xC0) { *len = 2; return (uint32_t)(c & 31) << 6 | (s[i + 1] & 63); }
    if ((c & 0xF0) == 0xE0 && i + 2 < n) { *len = 3; return (uint32_t)(c & 15) << 12 | (s[i + 1] & 63) << 6 | (s[i + 2] & 63); }
    if ((c & 0xF8) == 0xF0 && i + 3 < n) {
        *len = 4;
        return (uint32_t)(c & 7) << 18 | (s[i + 1] & 63) << 12 | (s[i + 2] & 63) << 6 | (s[i + 3] & 63);
    }
    *len = 1;
    return c;
}
static int is_space(uint32_t c)
{
    return c == ' ' || (c >= 9 && c <= 13) || c == 0x85 || c == 0xA0 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}
static int is_digit(uint32_t c) { return c >= '0' && c <= '9'; }
static int is_letter(uint32_t c)
{
    if (c < 0x80) return (c | 32) >= 'a' && (c | 32) <= 'z';
    if (is_space(c)) return 0;
    /* Latin-1 punctuation, general punctuation, arrows, maths, boxes, symbols */
    if (c < 0xC0 && c != 0xAA && c != 0xB5 && c != 0xBA) return 0;
    if (c == 0xD7 || c == 0xF7) return 0;
    if (c >= 0x2010 && c <= 0x2BFF) return 0;
    if (c >= 0x3000 && c <= 0x303F) return 0;
    if (c >= 0xFF00 && c <= 0xFF0F) return 0;
    if (c >= 0x1F000) return 0;
    return 1;
}
#define CL(i) cp_at(s, n, (i), &l)

/* the length of the next piece of s[i..n) */
static uint64_t piece(int pre, const char *s, uint64_t n, uint64_t i)
{
    int l, l2;
    uint32_t c = CL(i);
    /* contractions */
    if (c == '\'' && i + 1 < n) {
        static const char *suf[] = {"s", "t", "re", "ve", "m", "ll", "d"};
        for (int k = 0; k < 7; k++) {
            uint64_t sl = strlen(suf[k]), j;
            if (i + 1 + sl > n) continue;
            for (j = 0; j < sl; j++) {
                char ch = s[i + 1 + j];
                if (pre != PRE_GPT2 && ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
                if (ch != suf[k][j]) break;
            }
            if (j == sl) return 1 + sl;
        }
    }
    if (pre == PRE_GPT2) {
        /* ' ?\p{L}+| ?\p{N}+| ?[^\s\p{L}\p{N}]+' */
        uint64_t j = i;
        uint32_t d = c;
        if (c == ' ' && i + 1 < n) { j = i + 1; d = cp_at(s, n, j, &l2); }
        int kind = is_letter(d) ? 1 : is_digit(d) ? 2 : is_space(d) ? 0 : 3;
        if (kind) {
            uint64_t k = j;
            while (k < n) {
                uint32_t e = cp_at(s, n, k, &l2);
                if ((is_letter(e) ? 1 : is_digit(e) ? 2 : is_space(e) ? 0 : 3) != kind) break;
                k += (uint64_t)l2;
            }
            return k - i;
        }
    } else {
        /* [^\r\n\p{L}\p{N}]?\p{L}+ */
        uint64_t j = i;
        if (!is_letter(c) && !is_digit(c) && c != '\r' && c != '\n' && i + (uint64_t)l < n &&
            is_letter(cp_at(s, n, i + (uint64_t)l, &l2)))
            j = i + (uint64_t)l;
        if (is_letter(cp_at(s, n, j, &l2))) {
            uint64_t k = j;
            while (k < n && is_letter(cp_at(s, n, k, &l2))) k += (uint64_t)l2;
            return k - i;
        }
        /* \p{N}{1,3} (Llama 3) or \p{N} (Qwen 2) */
        if (is_digit(c)) {
            uint64_t k = i, most = pre == PRE_QWEN2 ? 1 : 3;
            while (k < n && k - i < most && is_digit((uint8_t)s[k])) k++;
            return k - i;
        }
        /* ' ?[^\s\p{L}\p{N}]+[\r\n]*' */
        j = i;
        if (c == ' ' && i + 1 < n) j = i + 1;
        {
            uint64_t k = j;
            while (k < n) {
                uint32_t d = cp_at(s, n, k, &l2);
                if (is_space(d) || is_letter(d) || is_digit(d)) break;
                k += (uint64_t)l2;
            }
            if (k > j) {
                while (k < n && (s[k] == '\r' || s[k] == '\n')) k++;
                return k - i;
            }
        }
        /* \s*[\r\n]+ */
        if (is_space(c)) {
            uint64_t k = i, last_nl = 0;
            while (k < n) {
                uint32_t d = cp_at(s, n, k, &l2);
                if (!is_space(d)) break;
                k += (uint64_t)l2;
                if (d == '\r' || d == '\n') last_nl = k;
            }
            if (last_nl) return last_nl - i;
        }
    }
    /* \s+(?!\S) | \s+ */
    if (is_space(c)) {
        uint64_t k = i, prev = i;
        while (k < n) {
            uint32_t d = cp_at(s, n, k, &l2);
            if (!is_space(d)) break;
            prev = k;
            k += (uint64_t)l2;
        }
        if (k < n && prev > i) return prev - i;
        return k - i;
    }
    return (uint64_t)l;
}

/* BPE over one piece; appends the token ids to out */
static int bpe(struct infer *m, const char *p, uint64_t n, int32_t *out, int cap, int *count)
{
    struct tokenizer *tk = &m->tok;
    char *buf = tk->scratch;
    uint32_t start[512], len[512];
    int ns = 0;
    uint64_t bl = 0;
    if (n > 250) {
        /* very long pieces are split; the merges never cross 250 bytes in practice */
        for (uint64_t i = 0; i < n; i += 250)
            if (bpe(m, p + i, n - i < 250 ? n - i : 250, out, cap, count)) return -1;
        return 0;
    }
    for (uint64_t i = 0; i < n; i++) {
        uint8_t b = (uint8_t)p[i];
        start[ns] = (uint32_t)bl;
        len[ns] = tk->blen[b];
        memcpy(buf + bl, tk->bchar[b], tk->blen[b]);
        bl += tk->blen[b];
        ns++;
    }
    char *pair = buf + 4096;
    for (;;) {
        int best = -1;
        int32_t best_rank = 0x7fffffff;
        for (int i = 0; i + 1 < ns; i++) {
            uint32_t a = len[i], b = len[i + 1];
            memcpy(pair, buf + start[i], a);
            pair[a] = ' ';
            memcpy(pair + a + 1, buf + start[i + 1], b);
            int32_t r = ht_get(&tk->merges, pair, a + 1 + b);
            if (r >= 0 && r < best_rank) { best_rank = r; best = i; }
        }
        if (best < 0) break;
        /* symbols are adjacent in buf, so a merge only joins lengths */
        len[best] += len[best + 1];
        for (int i = best + 1; i + 1 < ns; i++) { start[i] = start[i + 1]; len[i] = len[i + 1]; }
        ns--;
    }
    for (int i = 0; i < ns; i++) {
        int32_t id = ht_get(&tk->vocab, buf + start[i], len[i]);
        if (id < 0) return -1;
        if (*count >= cap) return -1;
        out[(*count)++] = id;
    }
    return 0;
}

int tok_encode(struct infer *m, const char *s, uint64_t n, int32_t *out, int cap)
{
    struct tokenizer *tk = &m->tok;
    int count = 0;
    if (tk->add_bos && tk->bos >= 0) out[count++] = tk->bos;
    uint64_t i = 0;
    while (i < n) {
        /* a special token written in the text */
        if (s[i] == '<') {
            int32_t hit = -1;
            uint64_t hl = 0;
            for (uint64_t k = i + 2; k <= n && k - i <= 64; k++) {
                if (s[k - 1] != '>') continue;
                int32_t id = ht_get(&tk->vocab, s + i, (uint32_t)(k - i));
                if (id >= 0 && tk->special[id]) { hit = id; hl = k - i; break; }
            }
            if (hit >= 0) {
                if (count >= cap) return -1;
                out[count++] = hit;
                i += hl;
                continue;
            }
        }
        /* a piece ends before the next '<' that starts a special token */
        uint64_t end = n;
        for (uint64_t k = i + 1; k < n; k++) {
            if (s[k] != '<') continue;
            for (uint64_t e = k + 2; e <= n && e - k <= 64; e++)
                if (s[e - 1] == '>') {
                    int32_t id = ht_get(&tk->vocab, s + k, (uint32_t)(e - k));
                    if (id >= 0 && tk->special[id]) { end = k; break; }
                }
            if (end != n) break;
        }
        while (i < end) {
            uint64_t pl = piece(tk->pre, s, end, i);
            if (bpe(m, s + i, pl, out, cap, &count)) return -1;
            i += pl;
        }
    }
    return count;
}

/* the bytes of a token: the printable characters mapped back to bytes */
int tok_decode(struct infer *m, int32_t id, char *out, int cap)
{
    struct tokenizer *tk = &m->tok;
    if (id < 0 || (uint32_t)id >= tk->n_vocab) return 0;
    struct gguf_str t = tk->text[id];
    if (tk->special[id]) return 0;
    int n = 0;
    for (uint64_t i = 0; i < t.len;) {
        int l;
        uint32_t cp = cp_at(t.p, t.len, i, &l);
        i += (uint64_t)l;
        int b = cp < 512 ? tk->unbyte[cp] : -1;
        if (b < 0 || n >= cap) return n;
        out[n++] = (char)b;
    }
    return n;
}
