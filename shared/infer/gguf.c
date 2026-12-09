/* GGUF (version 2 and 3) read from memory: the key-value pairs and the
 * tensor table. Nothing is copied; strings and arrays point into the file. */
#include "infer.h"

static int take(struct gguf *g, void *dst, uint64_t n)
{
    if (g->pos + n > g->size) return -1;
    memcpy(dst, g->base + g->pos, n);
    g->pos += n;
    return 0;
}

static uint64_t type_size(uint32_t t)
{
    static const uint8_t sz[] = {1, 1, 2, 2, 4, 4, 4, 1, 0, 0, 8, 8, 8};
    return t < sizeof sz ? sz[t] : 0;
}

static int read_str(struct gguf *g, struct gguf_str *s)
{
    if (take(g, &s->len, 8) || s->len > g->size - g->pos) return -1;
    s->p = (const char *)g->base + g->pos;
    g->pos += s->len;
    return 0;
}

static int skip_value(struct gguf *g, uint32_t type, struct gguf_kv *kv)
{
    if (type == GGUF_STRING) return read_str(g, &kv->str);
    if (type == GGUF_ARRAY) {
        if (take(g, &kv->arr_type, 4) || take(g, &kv->arr_n, 8)) return -1;
        kv->arr = g->base + g->pos;
        if (kv->arr_type == GGUF_STRING) {
            for (uint64_t i = 0; i < kv->arr_n; i++) {
                struct gguf_str s;
                if (read_str(g, &s)) return -1;
            }
            return 0;
        }
        uint64_t es = type_size(kv->arr_type);
        if (!es || kv->arr_n > (g->size - g->pos) / es) return -1;
        g->pos += es * kv->arr_n;
        return 0;
    }
    uint64_t n = type_size(type);
    if (!n || g->pos + n > g->size) return -1;
    memcpy(&kv->num, g->base + g->pos, n);
    g->pos += n;
    return 0;
}

int gguf_open(struct gguf *g, const void *base, uint64_t size)
{
    memset(g, 0, sizeof *g);
    g->base = base;
    g->size = size;
    uint32_t magic, version;
    if (take(g, &magic, 4) || magic != 0x46554747u || take(g, &version, 4) || version < 2 || version > 3) return -1;
    if (take(g, &g->n_tensors, 8) || take(g, &g->n_kv, 8)) return -1;
    if (g->n_kv > GGUF_MAX_KV || g->n_tensors > GGUF_MAX_TENSORS) return -2;
    for (uint64_t i = 0; i < g->n_kv; i++) {
        struct gguf_kv *kv = &g->kv[i];
        if (read_str(g, &kv->key) || take(g, &kv->type, 4) || skip_value(g, kv->type, kv)) return -1;
    }
    uint64_t align = 32;
    const struct gguf_kv *a = gguf_find(g, "general.alignment");
    if (a && a->type == GGUF_U32) align = (uint32_t)a->num;
    for (uint64_t i = 0; i < g->n_tensors; i++) {
        struct gguf_tensor *t = &g->tensors[i];
        uint32_t nd;
        if (read_str(g, &t->name) || take(g, &nd, 4) || nd > 4) return -1;
        for (int d = 0; d < 4; d++) t->ne[d] = 1;
        for (uint32_t d = 0; d < nd; d++)
            if (take(g, &t->ne[d], 8)) return -1;
        if (take(g, &t->type, 4) || take(g, &t->offset, 8)) return -1;
    }
    g->data = (g->pos + align - 1) / align * align;
    if (g->data > g->size) return -1;
    return 0;
}

static int str_is(struct gguf_str s, const char *z)
{
    uint64_t n = strlen(z);
    return s.len == n && !memcmp(s.p, z, n);
}

const struct gguf_kv *gguf_find(const struct gguf *g, const char *key)
{
    for (uint64_t i = 0; i < g->n_kv; i++)
        if (str_is(g->kv[i].key, key)) return &g->kv[i];
    return 0;
}

const struct gguf_tensor *gguf_tensor(const struct gguf *g, const char *name)
{
    for (uint64_t i = 0; i < g->n_tensors; i++)
        if (str_is(g->tensors[i].name, name)) return &g->tensors[i];
    return 0;
}

/* a number of any integer or float type, as a double-free integer/float pair */
int gguf_u32(const struct gguf *g, const char *key, uint32_t *out)
{
    const struct gguf_kv *kv = gguf_find(g, key);
    if (!kv) return -1;
    /* a per-layer array (granite 4 writes head_count_kv this way): the
       runner supports only equal values in every layer */
    if (kv->type == GGUF_ARRAY && (kv->arr_type == GGUF_U32 || kv->arr_type == GGUF_I32) && kv->arr_n) {
        uint32_t first, x;
        memcpy(&first, kv->arr, 4);
        for (uint64_t i = 1; i < kv->arr_n; i++) {
            memcpy(&x, kv->arr + 4 * i, 4);
            if (x != first) return -1;
        }
        *out = first;
        return 0;
    }
    switch (kv->type) {
    case GGUF_U8: case GGUF_I8: *out = (uint8_t)kv->num; return 0;
    case GGUF_U16: case GGUF_I16: *out = (uint16_t)kv->num; return 0;
    case GGUF_U32: case GGUF_I32: case GGUF_BOOL: *out = (uint32_t)kv->num; return 0;
    case GGUF_U64: case GGUF_I64: *out = (uint32_t)kv->num; return 0;
    }
    return -1;
}

int gguf_f32(const struct gguf *g, const char *key, float *out)
{
    const struct gguf_kv *kv = gguf_find(g, key);
    if (!kv) return -1;
    if (kv->type == GGUF_F32) { memcpy(out, &kv->num, 4); return 0; }
    if (kv->type == GGUF_F64) { double d; memcpy(&d, &kv->num, 8); *out = (float)d; return 0; }
    uint32_t u;
    if (gguf_u32(g, key, &u)) return -1;
    *out = (float)u;
    return 0;
}

int gguf_str(const struct gguf *g, const char *key, struct gguf_str *out)
{
    const struct gguf_kv *kv = gguf_find(g, key);
    if (!kv || kv->type != GGUF_STRING) return -1;
    *out = kv->str;
    return 0;
}

/* walk the items of a string array: *cursor starts at kv->arr */
struct gguf_str gguf_next_str(const uint8_t **cursor)
{
    struct gguf_str s;
    memcpy(&s.len, *cursor, 8);
    s.p = (const char *)*cursor + 8;
    *cursor += 8 + s.len;
    return s;
}
