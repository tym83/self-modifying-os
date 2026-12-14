/* The protocol module's platform layer: the kernel's events in, the kernel's
 * imports out, for an Amae program that hears the world and says commands.
 *
 * Why this file exists. The Amae toolchain pinned in tools/amae.lock
 * (feat/freestanding-wasm, PR 2 of the Amae freestanding design) builds an
 * Amae program into a WebAssembly module with the event interface of
 * shared/spec.md section 6, but its runtime drops letters and machine
 * answers: elsewhere souls (PR 3) and `ask machine` (PR 4) are not written
 * yet (docs/briefs/m1b-amae-requests.md, requests 1 and 2). This file takes
 * the place of the toolchain's runtime/wasm/wasm.c and carries the same
 * traffic as text, through the two channels the language already has on
 * every platform: what the world says (`hear world`) and what souls say
 * (`say`). It decides nothing. Every choice of the protocol (roles, votes,
 * trust, probation, rollback, the lead) is made by protocol/*.amae; this
 * file only turns events into lines and lines into imports.
 *
 * In: every event the kernel delivers becomes one JSON line of world source
 * 0, heard by the soul at `hear world`:
 *   {"event":"start","kernel":K,"t":MS,"runs":N}
 *   {"event":"tick","t":MS}                       once a second
 *   {"event":"letter","from":K,"t":MS,"body":"..."}
 *   {"event":"answer","req":N,"op":"read","t":MS,"status":S,"record":{...}}
 *   {"event":"answer","req":N,"op":"write","t":MS,"status":S,"index":I,"hash":"hex"}
 *   {"event":"answer","req":N,"op":"stop"|"start","t":MS,"status":S,"cpus":C}
 *   {"event":"refused","req":N,"rc":RC}          an import did not accept a request
 *   {"event":"presence","kernel":K,"state":0|1,"t":MS}
 * Out: every line a soul says is one JSON command:
 *   {"do":"say","text":"..."}                     console stream 1
 *   {"do":"letter","to":K,"body":"..."}           letter_send, kind 1
 *   {"do":"read","req":N,"index":I}               lineage_read; I = -1 is the head
 *   {"do":"write","req":N,"record":{...}}         lineage_write of a 2048-byte record
 *   {"do":"stop","req":N,"kernel":K,"reset":0|1}  slot_stop
 *   {"do":"start","req":N,"kernel":K,"gen":G}     slot_start
 * A line that is not a command is a fault of the program and is complained
 * about on stream 2.
 *
 * The start event's arguments are "protocol" and the kernel ID (spec section
 * 10); the kernel ID goes into the start line, and the program runs without
 * arguments and without patience, because the protocol lives as long as the
 * kernel. `now` in the program is the event clock (AMAE_CLOCK is not passed
 * on), so `wait N seconds` and every deadline follow the journal of events. */
#include "platform.h"
#include "core.h"
#include "lib/state.h"
#include "lib/mem.h"
#include "lib/fmt.h"
#include "wasm/alloc.h"
#include "wasm/events.h"
#include "wasm/imports.h"
#include "../shared/gen/selfos.h"

/* The compiler is run for the hosted platform, because only there does it
 * accept `hear world`; what it emits ends in a main() that hands the program
 * to amae_main. Here main is never an entry point: it is called once to learn
 * the program, and amae_main only keeps it. */
extern int main(int argc, char **argv);
static const Program *program;
int amae_main(const Program *p, int argc, char **argv) {
    (void)argc; (void)argv;
    program = p;
    return 0;
}
static const Program *amae_program(void) {
    if (!program) (void)main(0, 0);
    return program;
}

static World *world;
static int started, ended;
static WasmStart start;
static uint64_t start_ns, now_ns, tick_at, ticks;
static unsigned char *buffer;
static size_t capacity;
static uint32_t self = 0xFF;
static char *argv_run[3];

/* ------------------------------------------------------------- text out */

typedef struct { char *p; size_t n, cap; } Buf;
static Buf line;            /* the line being built for the world */

static void b_add(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->n + n + 1) * 2;
        b->p = oom(pf_realloc(b->p, cap));
        b->cap = cap;
    }
    amae_memcpy(b->p + b->n, s, n);
    b->n += n;
}
static void b_str(Buf *b, const char *s) { b_add(b, s, amae_strlen(s)); }
static void b_int(Buf *b, int64_t v) {
    char t[24];
    amae_snprintf(t, sizeof t, "%lld", (long long)v);
    b_str(b, t);
}
static void b_hex(Buf *b, const uint8_t *h, size_t n) {
    static const char d[] = "0123456789abcdef";
    b_add(b, "\"", 1);
    for (size_t i = 0; i < n; i++) { char c[2] = {d[h[i] >> 4], d[h[i] & 15]}; b_add(b, c, 2); }
    b_add(b, "\"", 1);
}
/* Bytes as a JSON string. Bytes outside printable ASCII become '?': letters
 * from a peer are untrusted, and the program reads them with `meaning of`. */
static void b_quote(Buf *b, const uint8_t *s, size_t n) {
    b_add(b, "\"", 1);
    for (size_t i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (c == '"' || c == '\\') { char e[2] = {'\\', (char)c}; b_add(b, e, 2); }
        else if (c >= 32 && c < 127) b_add(b, (const char *)&c, 1);
        else b_add(b, "?", 1);
    }
    b_add(b, "\"", 1);
}
static void key(Buf *b, const char *k) { b_add(b, ",\"", 2); b_str(b, k); b_add(b, "\":", 2); }
static void begin_line(const char *event) {
    line.n = 0;
    b_str(&line, "{\"event\":\"");
    b_str(&line, event);
    b_str(&line, "\"");
}
static void stamp(void) { key(&line, "t"); b_int(&line, (int64_t)(now_ns / 1000000)); }

/* The line becomes something the world said; souls hear it in order. */
static void end_line(void) {
    b_add(&line, "}\n", 2);
    AmaeEvent e = {0};
    e.kind = AMAE_EVENT_WORLD;
    e.time_ns = now_ns;
    e.number = 0;
    e.bytes = line.p;
    e.n = line.n;
    (void)amae_world_event(world, &e);
}

/* ------------------------------------------------------------- requests */

enum { REQ_READ = 1, REQ_WRITE, REQ_STOP, REQ_START };
#define PENDING 16
static struct { uint32_t req, op; } pending[PENDING];

static void remember(uint32_t req, uint32_t op) {
    for (unsigned i = 0; i < PENDING; i++)
        if (!pending[i].op) { pending[i].req = req; pending[i].op = op; return; }
}
static uint32_t forget(uint32_t req) {
    for (unsigned i = 0; i < PENDING; i++)
        if (pending[i].op && pending[i].req == req) { uint32_t op = pending[i].op; pending[i].op = 0; return op; }
    return 0;
}
static void refused(uint32_t req, int32_t rc) {
    begin_line("refused");
    key(&line, "req"); b_int(&line, req);
    key(&line, "rc"); b_int(&line, rc);
    end_line();
}

/* Letters the kernel's queue could not take yet wait here for a space event. */
#define HELD 8
static struct { uint32_t to, n; uint8_t bytes[SO_LETTER_MAX_PAYLOAD]; } held[HELD];
static unsigned nheld;

static void hold(uint32_t to, const uint8_t *p, uint32_t n) {
    if (nheld == HELD) {
        begin_line("unsent");
        key(&line, "to"); b_int(&line, to);
        end_line();
        return;
    }
    held[nheld].to = to;
    held[nheld].n = n;
    amae_memcpy(held[nheld].bytes, p, n);
    nheld++;
}
static void retry_held(void) {
    unsigned kept = 0;
    for (unsigned i = 0; i < nheld; i++) {
        int32_t rc = amae_import_letter_send((int32_t)held[i].to, 1, (int32_t)(uintptr_t)held[i].bytes,
                                             (int32_t)held[i].n);
        if (rc == 0) { if (kept != i) held[kept] = held[i]; kept++; }
    }
    nheld = kept;
}

/* ------------------------------------------------------- commands said */

static const Value *field(Value m, const char *k) {
    if (m.tag != T_MAP || !m.o) return 0;
    size_t n = amae_strlen(k);
    for (size_t i = 0; i < m.o->n; i++)
        if ((size_t)m.o->klen[i] == n && !amae_memcmp(m.o->keys[i], k, n)) return &m.o->v[i];
    return 0;
}
static int64_t num(Value m, const char *k) {
    const Value *v = field(m, k);
    return v && v->tag == T_INT ? v->i : 0;
}
static int is_str(Value m, const char *k, const char *want) {
    const Value *v = field(m, k);
    size_t n = amae_strlen(want);
    return v && v->tag == T_STR && (size_t)v->n == n && !amae_memcmp(v->s, want, n);
}
/* A hex string into n bytes; anything else leaves zeros. */
static void unhex(Value m, const char *k, uint8_t *out, size_t n) {
    const Value *v = field(m, k);
    if (!v || v->tag != T_STR || (size_t)v->n != 2 * n) return;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = 0;
        for (int j = 0; j < 2; j++) {
            char c = v->s[2 * i + j];
            b = (uint8_t)(b << 4 | (c >= 'a' ? c - 'a' + 10 : c >= 'A' ? c - 'A' + 10 : c - '0'));
        }
        out[i] = b;
    }
}
static uint32_t text(Value m, const char *k, uint8_t *out, size_t cap) {
    const Value *v = field(m, k);
    if (!v || v->tag != T_STR) return 0;
    size_t n = (size_t)v->n < cap ? (size_t)v->n : cap;
    amae_memcpy(out, v->s, n);
    return (uint32_t)n;
}

static struct so_lineage_record out_record;
static void make_record(Value r) {
    struct so_lineage_record *o = &out_record;
    amae_memset(o, 0, sizeof *o);
    o->kind = (uint32_t)num(r, "kind");
    o->index = (uint32_t)num(r, "index");
    o->round = (uint32_t)num(r, "round");
    o->kernel = (uint32_t)num(r, "kernel");
    o->generation = (uint32_t)num(r, "generation");
    o->author = (uint32_t)num(r, "author");
    o->witness = (uint32_t)num(r, "witness");
    o->decision = (uint32_t)num(r, "decision");
    o->task_class = (uint32_t)num(r, "task_class");
    o->image_size = (uint32_t)num(r, "image_size");
    unhex(r, "source", o->source_hash, 32);
    unhex(r, "image", o->image_hash, 32);
    unhex(r, "prev", o->prev_hash, 32);
    o->reason_length = text(r, "reason", o->reason, sizeof o->reason);
    o->trust_length = text(r, "trust", o->trust, sizeof o->trust);
}

static void console_line(int stream, const char *s, size_t n) {
    amae_import_console(stream, (int32_t)(uintptr_t)s, (int32_t)n);
}

static void command(const char *s, size_t n) {
    Value m = t_meaning(world, t_str(s, (int64_t)n));
    if (!world || world->poisoned || m.tag != T_MAP) {
        console_line(2, s, n);
        return;
    }
    uint32_t req = (uint32_t)num(m, "req");
    int32_t rc = 0;
    if (is_str(m, "do", "say")) {
        const Value *v = field(m, "text");
        if (v && v->tag == T_STR) console_line(1, v->s, (size_t)v->n);
        return;
    }
    if (is_str(m, "do", "letter")) {
        const Value *v = field(m, "body");
        uint32_t to = (uint32_t)num(m, "to");
        if (!v || v->tag != T_STR || v->n > SO_LETTER_MAX_PAYLOAD) { console_line(2, s, n); return; }
        if (nheld) { hold(to, (const uint8_t *)v->s, (uint32_t)v->n); return; }
        rc = amae_import_letter_send((int32_t)to, 1, (int32_t)(uintptr_t)v->s, (int32_t)v->n);
        if (rc == 0) hold(to, (const uint8_t *)v->s, (uint32_t)v->n);
        else if (rc < 0) { begin_line("unsent"); key(&line, "to"); b_int(&line, to); key(&line, "rc"); b_int(&line, rc); end_line(); }
        return;
    }
    if (is_str(m, "do", "read")) {
        rc = amae_import_lineage_read((int32_t)req, (int32_t)num(m, "index"));
        if (!rc) remember(req, REQ_READ);
    } else if (is_str(m, "do", "write")) {
        const Value *r = field(m, "record");
        if (!r) { console_line(2, s, n); return; }
        make_record(*r);
        rc = amae_import_lineage_write((int32_t)req, (int32_t)(uintptr_t)&out_record, (int32_t)sizeof out_record);
        if (!rc) remember(req, REQ_WRITE);
    } else if (is_str(m, "do", "stop")) {
        uint32_t arg = (uint32_t)num(m, "kernel") | (num(m, "reset") ? (uint32_t)SO_SLOT_RESET : 0);
        rc = amae_import_slot_stop((int32_t)req, (int32_t)arg);
        if (!rc) remember(req, REQ_STOP);
    } else if (is_str(m, "do", "start")) {
        rc = amae_import_slot_start((int32_t)req, (int32_t)num(m, "kernel"), (int32_t)num(m, "gen"));
        if (!rc) remember(req, REQ_START);
    } else {
        console_line(2, s, n);
        return;
    }
    if (rc) refused(req, rc);
}

/* ------------------------------------------------------------- the platform */

static Buf said[4];

uint64_t pf_monotonic_ns(void) { return now_ns; }
double pf_wall_seconds(void) {
    int64_t since = (int64_t)(now_ns - start_ns);
    return (double)start.wall_clock_ns / 1e9 + (double)since / 1e9;
}
void pf_write(int stream, const char *s, size_t n) {
    if (stream != 1) { amae_import_console(stream, (int32_t)(uintptr_t)s, (int32_t)n); return; }
    for (size_t i = 0; i < n; i++) {
        if (s[i] != '\n') { b_add(&said[1], s + i, 1); continue; }
        size_t len = said[1].n;
        said[1].n = 0;
        command(said[1].p, len);
    }
}
const char *pf_env(const char *name) {
    if (!amae_strcmp(name, "AMAE_CLOCK")) return NULL;    /* the event clock is the clock */
    for (uint32_t i = start.nenv; i > 0; i--)
        if (!amae_strcmp(start.names[i - 1], name)) return start.values[i - 1];
    return NULL;
}
int64_t pf_runs(const char key_[65]) { (void)key_; return start.run_count; }
int pf_args(char ***argv) { *argv = argv_run; return 2; }
void pf_start(World *w, int argc, char **argv) {
    (void)argc; (void)argv;
    w->capsrc = 1;
    w->src = oom(pf_alloc(sizeof(Source)));
    amae_memset(w->src, 0, sizeof(Source));
    w->src[0].fd = -1;
    w->nsrc = 1;
}
void pf_end_world(World *w) { (void)w; }
uint64_t pf_entropy(void) { return start.seed; }
int pf_timer_set(uint64_t deadline_ns) { return amae_import_timer_set((int64_t)deadline_ns); }
void pf_finish(int code) { (void)code; }

/* ------------------------------------------------------------- heap reports
 *
 * The module's memory is bounded by the start event (PROTOCOL_PAGES pages),
 * and a protocol that runs out of it traps. So that growth is seen long
 * before that, the module logs on console stream 3, once a minute of event
 * time, what its heap holds:
 *   HEAP t=S live=B blocks=N peak=B heap=B largest=B pages=P/L
 * (peak: the most that was live since the last report; largest: the largest
 * free block), and every ten minutes, and when memory runs out, where it is:
 *   HEAPMAP soul=NAME notes=B/N top=KEY:B,... vars=B letters=N/B heard=N/B scars=N/B
 * The reports only read memory and allocate nothing, so they change no
 * state of the program: a replay or a migrated copy goes on the same way. */
extern void wasm_heap_stats(size_t out[7]);
extern void wasm_heap_peak_reset(void);
extern size_t wasm_block_bytes(const void *p);

static char report[640];
static void report_line(void) {
    amae_import_console(3, (int32_t)(uintptr_t)report, (int32_t)amae_strlen(report));
}
static size_t value_bytes(Value v, int depth) {
    if (v.tag == T_STR) return wasm_block_bytes(v.s);
    if ((v.tag != T_LIST && v.tag != T_MAP) || !v.o || depth > 64) return 0;
    Obj *o = v.o;
    size_t n = wasm_block_bytes(o) + wasm_block_bytes(o->v) + wasm_block_bytes(o->keys) +
               wasm_block_bytes(o->klen) + wasm_block_bytes(o->index.e);
    for (size_t i = 0; i < o->n; i++) {
        n += value_bytes(o->v[i], depth + 1);
        if (o->keys) n += wasm_block_bytes(o->keys[i]);
    }
    for (size_t i = 0; i < o->index.cap; i++) n += wasm_block_bytes(o->index.e[i].key);
    return n;
}
static size_t slots_bytes(const Slot *mem, int n) {
    size_t b = wasm_block_bytes(mem);
    for (int i = 0; mem && i < n; i++)
        if (mem[i].set) b += value_bytes(mem[i].v, 0);
    return b;
}
static void heap_map(void) {
    if (!world || !world->p) return;
    for (size_t k = 0; k < world->nsouls; k++) {
        const Soul *s = world->order[k];
        size_t notes = wasm_block_bytes(s->notev) + wasm_block_bytes(s->notes.e), top[3] = {0, 0, 0};
        const char *topk[3] = {"", "", ""};
        for (size_t i = 0; i < s->notes.cap; i++) {
            const Entry *e = &s->notes.e[i];
            if (!e->key || e->val < 0 || (size_t)e->val >= s->nnotes) continue;
            size_t b = value_bytes(s->notev[e->val], 0) + wasm_block_bytes(e->key);
            notes += b;
            for (int j = 0; j < 3; j++)
                if (b > top[j]) {
                    for (int m = 2; m > j; m--) { top[m] = top[m - 1]; topk[m] = topk[m - 1]; }
                    top[j] = b; topk[j] = e->key;
                    break;
                }
        }
        const Program *p = world->p;
        size_t vars = 0;
        if (s->unit >= 0 && s->unit < p->nunits) vars += slots_bytes(s->mem, p->units[s->unit].nslots);
        for (size_t f = 0; f < s->nframes; f++)
            if (s->frames[f].unit >= 0 && s->frames[f].unit < p->nunits)
                vars += slots_bytes(s->frames[f].mem, p->units[s->frames[f].unit].nslots);
        size_t letters = wasm_block_bytes(s->letters);
        for (size_t i = 0; i < s->nletters; i++) letters += value_bytes(s->letters[i].v, 0);
        size_t heard = 0, nheard = 0, scars = 0, nscars = 0;
        for (size_t i = 0; i < world->nrels; i++) {
            const Rel *r = world->rels[i];
            if (r->b != s->id) continue;
            nheard += r->heard.n;
            nscars += r->scars.n;
            heard += wasm_block_bytes(r->heard.v);
            scars += wasm_block_bytes(r->scars.v);
            for (size_t j = 0; j < r->heard.n; j++) heard += value_bytes(r->heard.v[j], 0);
            for (size_t j = 0; j < r->scars.n; j++) scars += value_bytes(r->scars.v[j], 0);
        }
        amae_snprintf(report, sizeof report,
                      "HEAPMAP soul=%s notes=%lu/%lu top=%.24s:%lu,%.24s:%lu,%.24s:%lu vars=%lu letters=%lu/%lu "
                      "heard=%lu/%lu scars=%lu/%lu",
                      s->name ? s->name : "?", (unsigned long)notes, (unsigned long)s->nnotes, topk[0],
                      (unsigned long)top[0], topk[1], (unsigned long)top[1], topk[2], (unsigned long)top[2],
                      (unsigned long)vars, (unsigned long)s->nletters, (unsigned long)letters,
                      (unsigned long)nheard, (unsigned long)heard, (unsigned long)nscars, (unsigned long)scars);
        report_line();
    }
}
static void heap_report(int map) {
    size_t h[7];
    wasm_heap_stats(h);
    amae_snprintf(report, sizeof report, "HEAP t=%lu live=%lu blocks=%lu peak=%lu heap=%lu largest=%lu pages=%lu/%lu",
                  (unsigned long)(now_ns / 1000000000ull), (unsigned long)h[0], (unsigned long)h[1],
                  (unsigned long)h[2], (unsigned long)h[3], (unsigned long)h[4],
                  (unsigned long)wasm_memory_pages(), (unsigned long)h[6]);
    report_line();
    wasm_heap_peak_reset();
    if (map) heap_map();
}
_Noreturn void pf_out_of_memory(void) {
    static int dying;
    if (!dying) {
        dying = 1;
        size_t h[7];
        wasm_heap_stats(h);
        amae_snprintf(report, sizeof report, "HEAP out of memory: a request of %lu bytes found no room",
                      (unsigned long)h[5]);
        report_line();
        heap_report(1);
    }
    __builtin_trap();
}

/* ------------------------------------------------------------- the exports */

int32_t amae_wasm_init(void) {
    wasm_alloc_init();
    return 0;
}

int32_t amae_wasm_alloc(int32_t len) {
    if (len < 0) return 0;
    size_t n = len ? (size_t)len : 1;
    if (n > capacity) {
        pf_free(buffer);
        buffer = oom(pf_alloc(n));
        capacity = n;
    }
    return (int32_t)(uintptr_t)buffer;
}

static void arm_tick(void) {
    tick_at = now_ns + 1000000000ull;
    (void)amae_import_timer_set((int64_t)tick_at);
}

static int begin(const AmaeEvent *e) {
    if (start.memory_limit_pages && wasm_memory_pages() > start.memory_limit_pages) (void)oom(NULL);
    wasm_alloc_limit(start.memory_limit_pages);
    start_ns = now_ns = e->time_ns;
    if (start.argc == 3 && !amae_strcmp(start.argv[1], "protocol") && start.argv[2][0] >= '0' &&
        start.argv[2][0] <= '2' && !start.argv[2][1])
        self = (uint32_t)(start.argv[2][0] - '0');
    else
        return AMAE_EXIT_BASE + 64;
    argv_run[0] = (char *)"protocol";
    argv_run[1] = (char *)"--patience=0";
    argv_run[2] = 0;
    int r = amae_world_start(&world, amae_program(), 2, argv_run, start.round_budget);
    if (r != AMAE_MORE) return r;
    begin_line("start");
    key(&line, "kernel"); b_int(&line, self);
    stamp();
    key(&line, "runs"); b_int(&line, start.run_count);
    end_line();
    arm_tick();
    AmaeEvent go = {0};
    go.kind = AMAE_EVENT_CONTINUE;
    go.time_ns = e->time_ns;
    return amae_world_event(world, &go);
}

static void record_json(const uint8_t *p) {
    struct so_lineage_record r;
    amae_memcpy(&r, p, sizeof r);
    b_str(&line, "{\"kind\":"); b_int(&line, r.kind);
    key(&line, "index"); b_int(&line, r.index);
    key(&line, "round"); b_int(&line, r.round);
    key(&line, "kernel"); b_int(&line, r.kernel);
    key(&line, "generation"); b_int(&line, r.generation);
    key(&line, "author"); b_int(&line, r.author);
    key(&line, "witness"); b_int(&line, r.witness);
    key(&line, "decision"); b_int(&line, r.decision);
    key(&line, "writer"); b_int(&line, r.writer);
    key(&line, "task_class"); b_int(&line, r.task_class);
    key(&line, "image_size"); b_int(&line, r.image_size);
    key(&line, "sum_round"); b_int(&line, r.sum_round);
    key(&line, "sum_open"); b_int(&line, r.sum_open);
    key(&line, "sum_target"); b_int(&line, r.sum_target);
    key(&line, "sum_author"); b_int(&line, r.sum_author);
    key(&line, "sum_witness"); b_int(&line, r.sum_witness);
    key(&line, "sum_leader"); b_int(&line, r.sum_leader);
    key(&line, "sum_standby"); b_int(&line, r.sum_standby);
    key(&line, "sum_generation");
    b_str(&line, "["); b_int(&line, r.sum_generation[0]); b_str(&line, ",");
    b_int(&line, r.sum_generation[1]); b_str(&line, ","); b_int(&line, r.sum_generation[2]); b_str(&line, "]");
    key(&line, "source"); b_hex(&line, r.source_hash, 32);
    key(&line, "image"); b_hex(&line, r.image_hash, 32);
    key(&line, "tool"); b_hex(&line, r.tool_hash, 32);
    key(&line, "prev"); b_hex(&line, r.prev_hash, 32);
    key(&line, "hash"); b_hex(&line, r.hash, 32);
    key(&line, "reason");
    b_quote(&line, r.reason, r.reason_length < sizeof r.reason ? r.reason_length : sizeof r.reason);
    key(&line, "trust");
    b_quote(&line, r.trust, r.trust_length < sizeof r.trust ? r.trust_length : sizeof r.trust);
    b_str(&line, "}");
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void answer(const AmaeEvent *e) {
    uint32_t req = (uint32_t)e->number;
    uint32_t op = forget(req);
    const uint8_t *p = (const uint8_t *)e->bytes;
    static const char *const names[] = {"", "read", "write", "stop", "start"};
    begin_line("answer");
    key(&line, "req"); b_int(&line, req);
    key(&line, "op"); b_str(&line, "\""); b_str(&line, names[op <= 4 ? op : 0]); b_str(&line, "\"");
    stamp();
    int32_t status = e->n >= 4 ? (int32_t)le32(p) : -(int32_t)SO_AMAE_EINVAL;
    key(&line, "status"); b_int(&line, status);
    if (status == 0 && op == REQ_READ && e->n >= 4 + sizeof(struct so_lineage_record)) {
        key(&line, "record");
        record_json(p + 4);
    } else if (status == 0 && op == REQ_WRITE && e->n >= 40) {
        key(&line, "index"); b_int(&line, le32(p + 4));
        key(&line, "hash"); b_hex(&line, p + 8, 32);
    } else if ((op == REQ_STOP || op == REQ_START) && e->n >= 8) {
        key(&line, "cpus"); b_int(&line, le32(p + 4));
    }
    end_line();
}

int32_t amae_wasm_step(int32_t ptr, int32_t len) {
    uint64_t end = (uint64_t)(uint32_t)ptr + (uint64_t)(uint32_t)len;
    if (len < 0 || end > (uint64_t)wasm_memory_pages() * 65536) return AMAE_BAD_EVENT;
    AmaeEvent e;
    WasmStart decoded;
    int bad = amae_decode_event((const unsigned char *)(uintptr_t)(uint32_t)ptr, (size_t)len, &e, &decoded);
    if (bad) return bad;
    int r, ticked = 0;
    if (e.kind == AMAE_EVENT_START) {
        if (started) return AMAE_OUT_OF_ORDER;
        started = 1;
        start = decoded;
        r = begin(&e);
    } else {
        if (!started || ended) return AMAE_OUT_OF_ORDER;
        if (e.time_ns > now_ns) now_ns = e.time_ns;
        AmaeEvent go = e;
        switch (e.kind) {
        case AMAE_EVENT_LETTER:
            begin_line("letter");
            key(&line, "from"); b_int(&line, (int64_t)e.number);
            stamp();
            key(&line, "body"); b_quote(&line, (const uint8_t *)e.bytes, e.n);
            end_line();
            go.kind = AMAE_EVENT_CONTINUE;
            break;
        case AMAE_EVENT_ANSWER:
            answer(&e);
            go.kind = AMAE_EVENT_CONTINUE;
            break;
        case AMAE_EVENT_PRESENCE:
            begin_line("presence");
            key(&line, "kernel"); b_int(&line, (int64_t)e.number);
            key(&line, "state"); b_int(&line, e.state);
            stamp();
            end_line();
            break;
        case AMAE_EVENT_SPACE:
            retry_held();
            break;
        case AMAE_EVENT_TIMER:
            if (e.number == tick_at) {
                arm_tick();
                begin_line("tick");
                stamp();
                end_line();
                ticks++;
                ticked = 1;
            }
            break;
        default:
            break;
        }
        r = amae_world_event(world, &go);
        if (ticked && ticks % 60 == 0)
            heap_report(ticks % 600 == 0);
    }
    if (r >= AMAE_EXIT_BASE) ended = 1;
    return r;
}
