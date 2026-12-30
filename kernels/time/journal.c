/*
 * time: the deterministic core.
 *
 * The recorder CPU is the only place where the outside world enters this
 * kernel: timer ticks, serial bytes, IPIs, letters and ring events are
 * appended to an append-only journal, each with a logical time stamp. The
 * executor CPU consumes inputs only from the journal: it folds each entry
 * into the kernel state, publishes the state hash with the entry index, and
 * then performs the entry's effects (letters, output, handoff). Replay folds
 * the same entries with effects suppressed and must reach the same hash.
 *
 * The journal is bounded. It is cut into JOURNAL_SEGMENTS segments used in
 * turn. When the current segment holds enough entries, the recorder ends it
 * with a J_CHECKPOINT entry and goes on in the next one; the executor, when
 * it folds that entry, saves its folded state (struct state and the WebAssembly
 * modules) as the checkpoint of the next segment. Replay starts from the
 * latest checkpoint at or before the published index. The recorder reuses a
 * segment only after the executor has written the checkpoint of the segment
 * it leaves, so the previous checkpoint and its entries are always kept as
 * well: the state can be wound back to it.
 */
#include "kernel.h"

#define J_MAGIC 0x4C4E524A
#define JHDR_MAGIC 0x4C414E524E4A4C46ull /* the segmented journal */
#define JCKPT_MAGIC 0x54504B434E524A4Cull

/* Layout inside JOURNAL_BASE..JOURNAL_END: the header page, the effects page,
   one checkpoint area per segment, then the segments. A build with
   JOURNAL_SMALL (make TIME_JOURNAL=small) keeps tiny segments, so that tests
   wrap the journal many times in minutes. */
#define JOURNAL_SEGMENTS 3
#define JOURNAL_CKPT_SIZE 0x400000ull
#define JOURNAL_CKPT_BASE (JOURNAL_BASE + 0x2000)
#define JOURNAL_SEG_BASE (JOURNAL_CKPT_BASE + JOURNAL_SEGMENTS * JOURNAL_CKPT_SIZE)
#ifdef JOURNAL_SMALL
#define JOURNAL_SEGMENT_ENTRIES 256
#define JOURNAL_SEGMENT_SIZE 0x400000ull
#else
#define JOURNAL_SEGMENT_ENTRIES 2048
#define JOURNAL_SEGMENT_SIZE (((JOURNAL_END - JOURNAL_SEG_BASE) / JOURNAL_SEGMENTS) & ~0xFFFull)
#endif
_Static_assert(JOURNAL_SEG_BASE + JOURNAL_SEGMENTS * JOURNAL_SEGMENT_SIZE <= JOURNAL_END, "journal layout");

enum { J_TICK = 1, J_SERIAL, J_IPI, J_LETTER, J_CORRUPT, J_RESYNC, J_WORK, J_RESULT,
       J_MODULE_DATA, J_MODULE_COMMIT, J_MODULE_OWNER, J_ANSWER, J_CHECKPOINT };

/* J_ANSWER: the machinery's answer to a request of time's protocol module */
struct j_answer {
    u32 id, len;
    u8 bytes[SO_LINEAGE_RECORD_SIZE + 64];
};

struct work {
    u64 id, input, result;
    u32 cpu, pad;
};

struct jhdr {
    u64 magic;
    volatile u64 count; /* committed entries since the cold boot */
    volatile u64 bytes; /* committed bytes in the current segment */
    volatile u64 seg;   /* the current segment's number; it lives in slot seg % JOURNAL_SEGMENTS */
    volatile u64 first[JOURNAL_SEGMENTS];  /* index of the first entry each slot holds */
    volatile u64 number[JOURNAL_SEGMENTS]; /* the segment number each slot holds; ~0 none */
    volatile u64 checkpointed; /* the newest segment whose checkpoint the executor wrote */
    volatile u64 switching;    /* 1 + the index of a J_CHECKPOINT entry while the recorder moves on */
};

/* A checkpoint: the folded state after the J_CHECKPOINT entry that ended the
   previous segment, that is before the first entry of its own segment. */
struct jckpt {
    u64 magic, number, index, bytes, sum;
    volatile u64 valid;
    u64 pad[2];
};

struct jentry {
    u32 magic;
    u16 type;
    u16 len;
    u64 lt;
    u32 crc;
    u32 pad;
    u8 payload[];
};

struct j_tick {
    u64 tick;
    u64 beat_word[3];
    u32 state_word[3];
    u32 pad;
};

struct j_ring {
    u8 src;
    u8 pad[3];
    u32 reason;
    u32 epoch;
    u32 pad2;
};

/* Effect-side bookkeeping that must survive a restart (lives next to the journal). */
struct effects {
    u64 data_sent[3];
    u64 stream_sent[3];
    u32 space_seen[3];
    u32 pad;
    u64 data_full_waits[3];
};

#define JHDR ((struct jhdr *)JOURNAL_BASE)
#define EFFECTS ((struct effects *)(JOURNAL_BASE + 0x1000))
#define CKPT(slot) ((struct jckpt *)(JOURNAL_CKPT_BASE + (u64)(slot) * JOURNAL_CKPT_SIZE))
#define SEG(slot) (JOURNAL_SEG_BASE + (u64)(slot) * JOURNAL_SEGMENT_SIZE)

/* ---- kernel state: everything here is a pure function of the journal ---- */
struct peer_state {
    u64 last_seq, letters, data, data_bad, stream, heartbeats, reports, corrupt, resyncs, lost;
    u64 last_hb_tick, word, word_tick;
    u32 peer_hears, peer_gen;
};

struct state {
    u64 entries, lt, ticks, beat, ipi_letter, ipi_wake, serial_bytes;
    u32 line_len, graph_gen, graph_restarts, halts, hears, cmd, cmd_arg, pad;
    u8 line[192];
    struct peer_state peer[3];
    struct work pending;
    u64 work_count[2], work_hash;
    u64 module_hash;
    u32 module_bytes, module_crc;
};

enum { CMD_NONE = 0, CMD_RESTART_GRAPH, CMD_HALT, CMD_STAT, CMD_BASELINE, CMD_MIGRATE, CMD_WEDGE, CMD_USER,
       CMD_DEAF, CMD_PTRAP };

static struct state st;
static u8 user[192]; /* the last user line, for its effects */
static int replaying;
static u64 replay_tail;
static u8 module_snapshot[SO_SNAPSHOT_SLOT_SIZE];
static volatile struct so_status *self_status = (void *)(SO_STATUS_BASE + 0x1000ull * SO_KERNEL_TIME);
static struct ring out_ring[3], in_ring[3];
static volatile u32 halt_req, halt_ack;
static volatile u64 recorder_tick_base;
/* Only the recorder publishes dispatch/completion entries. CPU 0 returns its
   completed work through this release/acquire mailbox, never into the journal. */
static struct work dispatch, completed;
static volatile u32 completion_ready;
static u64 work_sequence;
static int work_inflight;

static u64 work_value(u64 input)
{
    u64 x = input;
    for (unsigned i = 0; i < 4096; i++) x = (x ^ (x >> 17)) * 0x9e3779b97f4a7c15ull + i;
    return x;
}

static void execute_work(const struct work *w)
{
    completed = *w;
    completed.cpu = (u32)cpu_slot();
    if (completed.cpu != w->cpu) panic("work dispatched to wrong CPU");
    completed.result = work_value(w->input);
    __atomic_store_n(&completion_ready, 1, __ATOMIC_RELEASE);
}

static const char *kname(unsigned k) { return k == 0 ? "time" : k == 1 ? "graph" : k == 2 ? SELFOS_THIRD : "?"; }
static void heartbeat_step(void);
static unsigned third(unsigned a, unsigned b) { return 3 - a - b; }

static u64 align8(u64 v) { return (v + 7) & ~7ull; }

/* ---- journal append (recorder CPU only) ---- */
static u64 rec_lt;

static void j_append(u16 type, const void *p, u16 len)
{
    u64 off = JHDR->bytes;
    u64 need = align8(sizeof(struct jentry) + len);
    if (off + need > JOURNAL_SEGMENT_SIZE)
        panic("journal segment full: the executor fell a whole segment behind");
    struct jentry *e = (struct jentry *)(SEG(JHDR->seg % JOURNAL_SEGMENTS) + off);
    e->magic = J_MAGIC;
    e->type = type;
    e->len = len;
    e->lt = ++rec_lt;
    e->pad = 0;
    memcpy(e->payload, p, len);
    e->crc = crc32c(0, e->payload, len);
    barrier();
    JHDR->bytes = off + need;
    barrier();
    JHDR->count = JHDR->count + 1;
}

/* The second half of a move to the next segment, after its J_CHECKPOINT
   entry is committed (also finished at a restart that cut it short). */
static void j_switch(void)
{
    u64 s = JHDR->seg + 1;
    unsigned slot = (unsigned)(s % JOURNAL_SEGMENTS);
    JHDR->first[slot] = JHDR->count;
    JHDR->number[slot] = s;
    barrier();
    JHDR->bytes = 0;
    JHDR->seg = s;
    barrier();
    JHDR->switching = 0;
}

/* End the current segment when it is full enough and the executor has
   written its checkpoint; the slot taken next loses its old segment and
   checkpoint first. Called between whole groups of entries, never inside a
   snapshot transfer. Returns 1 when it appended. */
static int j_next_segment(void)
{
    u64 s = JHDR->seg;
    if (JHDR->count - JHDR->first[s % JOURNAL_SEGMENTS] < JOURNAL_SEGMENT_ENTRIES &&
        JHDR->bytes < JOURNAL_SEGMENT_SIZE / 2)
        return 0;
    if (__atomic_load_n(&JHDR->checkpointed, __ATOMIC_ACQUIRE) < s)
        return 0;
    unsigned next = (unsigned)((s + 1) % JOURNAL_SEGMENTS);
    CKPT(next)->valid = 0;
    JHDR->number[next] = ~0ull;
    barrier();
    JHDR->switching = 1 + JHDR->count;
    barrier();
    u64 number = s + 1;
    j_append(J_CHECKPOINT, &number, sizeof number);
    j_switch();
    return 1;
}

/* ---- fold: state transition per entry ---- */
static void parse_line(void)
{
    st.line[st.line_len < sizeof st.line ? st.line_len : sizeof st.line - 1] = 0;
    const char *l = (const char *)st.line;
    if (!memcmp(l, "restart graph ", 14)) {
        st.cmd = CMD_RESTART_GRAPH;
        st.cmd_arg = (u32)(l[14] - '0');
        st.graph_gen = st.cmd_arg;
        st.graph_restarts++;
    } else if (!memcmp(l, "halt", 4)) {
        st.cmd = CMD_HALT;
        st.halts++;
    } else if (!memcmp(l, "wedge", 5)) {
        st.cmd = CMD_WEDGE;
    } else if (!memcmp(l, "deaf", 4)) {
        st.cmd = CMD_DEAF;
    } else if (!memcmp(l, "ptrap", 5)) {
        /* a test of the protocol module's recovery: its next step faults */
        st.cmd = CMD_PTRAP;
    } else if (!memcmp(l, "stat", 4)) {
        st.cmd = CMD_STAT;
    } else if (!memcmp(l, "baseline", 8)) {
        st.cmd = CMD_BASELINE;
    } else if (!memcmp(l, "migrate", 7)) {
        st.cmd = CMD_MIGRATE;
        st.cmd_arg = !memcmp(l, "migrate halt", 12);
    } else {
        /* the user's work (work.c); the line stays until the effects ran */
        st.cmd = CMD_USER;
        memcpy(user, st.line, sizeof user);
    }
    st.line_len = 0;
    memset(st.line, 0, sizeof st.line);
}

static int alive(const struct peer_state *p)
{
    /* a peer that was never heard on either path (an empty partition) is not alive */
    u64 lim = SO_SILENCE_BEATS * SO_TICK_HZ;
    if (p->last_hb_tick == 0 && p->word == 0)
        return 0;
    return st.ticks - p->last_hb_tick < lim || st.ticks - p->word_tick < lim;
}

static void fold(const struct jentry *e)
{
    int module_replay = replaying || st.entries < replay_tail;
    st.entries++;
    st.lt = e->lt;
    st.cmd = CMD_NONE;
    switch (e->type) {
    case J_MODULE_DATA: {
        u32 offset;
        if (e->len < 4) panic("snapshot journal chunk");
        memcpy(&offset, e->payload, 4);
        if (offset == 0) { st.module_bytes = 0; st.module_crc = 0; }
        if (offset != st.module_bytes || offset > sizeof module_snapshot - (e->len - 4))
            panic("snapshot journal offset");
        memcpy(module_snapshot + offset, e->payload + 4, e->len - 4);
        st.module_bytes += e->len - 4;
        st.module_crc = crc32c(st.module_crc, e->payload + 4, e->len - 4);
        break;
    }
    case J_MODULE_COMMIT: {
        const struct so_snapshot *s = (const void *)module_snapshot;
        u64 sequence;
        memcpy(&sequence, e->payload, 8);
        if (s->sequence != sequence || st.module_bytes != sizeof *s + s->debt_bytes + s->memory_bytes)
            panic("snapshot journal commit");
        wasm_replay_mode(module_replay, st.hears);
        wasm_work(5, (u64)(uintptr_t)s);
        st.module_bytes = 0; st.module_crc = 0;
        st.module_hash = wasm_state_hash();
        break;
    }
    case J_MODULE_OWNER:
        wasm_replay_mode(module_replay, st.hears);
        wasm_work(7, (u64)(uintptr_t)e->payload);
        st.module_hash = wasm_state_hash();
        break;
    case J_ANSWER: {
        const struct j_answer *a = (const void *)e->payload;
        wasm_replay_mode(module_replay, st.hears);
        protocol_answer(a->id, a->bytes, a->len);
        break;
    }
    case J_WORK:
        if (st.pending.id) panic("overlapping journal work");
        memcpy(&st.pending, e->payload, sizeof st.pending);
        break;
    case J_RESULT: {
        const struct work *w = (const void *)e->payload;
        if (w->id != st.pending.id || w->input != st.pending.input ||
            w->cpu != st.pending.cpu || w->cpu > 1 || w->result != work_value(w->input))
            panic("journal work result mismatch");
        st.work_count[w->cpu]++;
        st.work_hash = (st.work_hash * 0x100000001b3ull) ^ w->result ^ w->id ^ w->cpu;
        memset(&st.pending, 0, sizeof st.pending);
        break;
    }
    case J_TICK: {
        const struct j_tick *t = (const void *)e->payload;
        st.ticks = t->tick;
        for (int k = 0; k < 3; k++) {
            if (k == SO_KERNEL_TIME)
                continue;
            if (t->beat_word[k] != st.peer[k].word) {
                st.peer[k].word = t->beat_word[k];
                st.peer[k].word_tick = st.ticks;
            }
        }
        if (st.ticks % SO_TICK_HZ == 0) {
            st.beat++;
            u32 h = 1u << SO_KERNEL_TIME;
            for (int k = 1; k < 3; k++)
                if (alive(&st.peer[k]))
                    h |= 1u << k;
            st.hears = h;
            /* replaying the journal is the main loop's work: it keeps the
               beat word moving although replay sends no letters */
            if (replaying) heartbeat_step();
        }
        break;
    }
    case J_SERIAL:
        for (u16 i = 0; i < e->len; i++) {
            u8 c = e->payload[i];
            st.serial_bytes++;
            if (c == '\r' || c == '\n') {
                if (st.line_len)
                    parse_line();
            } else if (st.line_len < sizeof st.line - 1) {
                st.line[st.line_len++] = c;
            }
        }
        break;
    case J_IPI: {
        const u32 *v = (const u32 *)e->payload;
        st.ipi_letter += v[0];
        st.ipi_wake += v[1];
        break;
    }
    case J_LETTER: {
        const struct so_letter *h = (const void *)e->payload;
        const u8 *pl = e->payload + sizeof *h;
        struct peer_state *p = &st.peer[h->src % 3];
        p->letters++;
        p->last_seq = h->seq;
        if (h->kind == SO_LETTER_KIND_PROTOCOL) {
            wasm_replay_mode(module_replay, st.hears);
            protocol_letter(h->src, pl, h->payload_len);
            break;
        }
        if (h->kind != SO_LETTER_KIND_SYSTEM)
            break;
        if (h->type == SO_TYPE_MACHINE_ANS && h->payload_len >= sizeof(struct so_machine_header)) {
            const struct so_machine_header *mh = (const void *)pl;
            if (mh->origin == SO_KERNEL_TIME && mh->length == h->payload_len - sizeof *mh) {
                if ((mh->request & 0xF0000000u) == 0xF0000000u) {
                    /* an answer to the machinery's own request (the journal,
                       the archive), live only: replay has no machinery flow */
                    if (!replaying) machine_internal_answer(mh->operation, pl + sizeof *mh, mh->length);
                    break;
                }
                wasm_replay_mode(module_replay, st.hears);
                protocol_answer(mh->request, pl + sizeof *mh, mh->length);
            }
            break;
        }
        if (h->type == SO_TYPE_DATA) {
            int ok = h->payload_len == SO_DATA_PAYLOAD;
            for (u32 i = 0; ok && i < h->payload_len; i++)
                ok = pl[i] == (u8)(h->seq + i);
            p->data++;
            if (!ok)
                p->data_bad++;
        } else if (h->type == SO_TYPE_STREAM) {
            p->stream++;
        } else if (h->type == SO_TYPE_HEARTBEAT) {
            const struct so_heartbeat *hb = (const void *)pl;
            p->heartbeats++;
            p->last_hb_tick = st.ticks;
            p->peer_hears = hb->hears;
            p->peer_gen = hb->generation;
        } else if (h->type == SO_TYPE_CORRUPT) {
            p->reports++;
        } else if (h->type == SO_TYPE_BOOT) {
            p->peer_gen = h->sender_gen;
        }
        break;
    }
    case J_CORRUPT: {
        const struct j_ring *r = (const void *)e->payload;
        st.peer[r->src % 3].corrupt++;
        break;
    }
    case J_RESYNC: {
        const struct j_ring *r = (const void *)e->payload;
        st.peer[r->src % 3].resyncs++;
        break;
    }
    case J_CHECKPOINT:
        /* the state after this entry is the next segment's checkpoint */
        if (st.module_bytes) panic("checkpoint inside a snapshot transfer");
        break;
    }
    if (st.cmd == CMD_PTRAP) protocol_inject_fault();
    if (e->type == J_TICK || st.cmd == CMD_BASELINE || st.cmd == CMD_MIGRATE) {
        wasm_replay_mode(module_replay, st.hears);
        u64 now = st.ticks * (1000000000 / SO_TICK_HZ);
        if (e->type == J_TICK) {
            for (unsigned i = 0; i < 10; i++) wasm_work(1, now);
            protocol_step(now);
        } else wasm_work(st.cmd == CMD_BASELINE ? 2 : st.cmd_arg ? 8 : 3, now);
        st.module_hash = wasm_state_hash();
    }
}

static void state_hash(u8 out[32]) { sha256(&st, sizeof st, out); }

/* ---- checkpoints (executor CPU) ---- */
static u64 sum64(const void *p, u64 n)
{
    const u64 *w = p;
    u64 h = 0x9e3779b97f4a7c15ull ^ n;
    for (u64 i = 0; i < n / 8; i++) h = (h ^ w[i]) * 0x100000001b3ull + (h >> 29);
    return h;
}

static void checkpoint_save(u64 number)
{
    struct jckpt *c = CKPT(number % JOURNAL_SEGMENTS);
    c->valid = 0;
    barrier();
    u8 *p = (u8 *)(c + 1);
    u64 cap = JOURNAL_CKPT_SIZE - sizeof *c;
    memcpy(p, &st, sizeof st);
    u64 n = align8(sizeof st);
    n += wasm_checkpoint_save(p + n, cap - n);
    c->magic = JCKPT_MAGIC;
    c->number = number;
    c->index = st.entries;
    c->bytes = n;
    c->sum = sum64(p, n);
    barrier();
    c->valid = 1;
    if (!replaying)
        kprintf("CHECKPOINT kernel=time segment=%lu index=%lu bytes=%lu\n", number, st.entries, n);
}

/* The executor folded a J_CHECKPOINT entry: its checkpoint is written once
   (replay rewrites one only if a halt cut it off). */
static void checkpoint_at(const struct jentry *e)
{
    u64 number;
    memcpy(&number, e->payload, sizeof number);
    const struct jckpt *c = CKPT(number % JOURNAL_SEGMENTS);
    if (!(c->valid && c->magic == JCKPT_MAGIC && c->number == number && c->index == st.entries))
        checkpoint_save(number);
    if (JHDR->checkpointed < number)
        __atomic_store_n(&JHDR->checkpointed, number, __ATOMIC_RELEASE);
}

static int checkpoint_usable(unsigned slot, u64 target)
{
    const struct jckpt *c = CKPT(slot);
    return c->valid && c->magic == JCKPT_MAGIC && JHDR->number[slot] == c->number && JHDR->first[slot] == c->index &&
           c->index <= target && c->index <= JHDR->count && c->bytes <= JOURNAL_CKPT_SIZE - sizeof *c &&
           c->sum == sum64(c + 1, c->bytes);
}

static u64 rdtsc(void)
{
    u32 lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (u64)hi << 32 | lo;
}

static void publish(void)
{
    u8 h[32];
    state_hash(h);
    for (int i = 0; i < 32; i++)
        self_status->published_hash[i] = h[i];
    barrier();
    self_status->published_index = st.entries;
}

/* ---- effects (live only) ---- */

/* System letters that met a full ring wait here, in order, until the ring has
   room (spec section 2): they are never dropped. A queued heartbeat is
   refreshed by a newer one instead of queueing a stale view behind it. */
#define PENDING_MAX 32
struct pending_letter {
    u16 type;
    u8 kind;
    u8 pad;
    u32 len;
    u8 payload[SO_LETTER_MAX_PAYLOAD];
};
static struct pending_letter pending[3][PENDING_MAX];
static unsigned pending_count[3];

static int pending_flush(unsigned k)
{
    unsigned sent = 0;
    while (sent < pending_count[k]) {
        struct pending_letter *l = &pending[k][sent];
        if (ring_send(&out_ring[k], l->kind, l->type, l->payload, l->len, TIME_GENERATION))
            break;
        self_status->sent[k]++;
        sent++;
    }
    if (sent) {
        pending_count[k] -= sent;
        for (unsigned i = 0; i < pending_count[k]; i++)
            pending[k][i] = pending[k][i + sent];
        ho_send_ipi(ptable->parts[k].wake_apic, SO_VEC_LETTER);
    }
    return pending_count[k] == 0;
}

static void send_letter(unsigned k, u8 kind, u16 type, const void *p, u32 len)
{
    if (pending_flush(k) && ring_send(&out_ring[k], kind, type, p, len, TIME_GENERATION) == 0) {
        self_status->sent[k]++;
        ho_send_ipi(ptable->parts[k].wake_apic, SO_VEC_LETTER);
        return;
    }
    struct pending_letter *l = 0;
    if (type == SO_TYPE_HEARTBEAT && kind == SO_LETTER_KIND_SYSTEM)
        for (unsigned i = 0; i < pending_count[k]; i++)
            if (pending[k][i].type == SO_TYPE_HEARTBEAT && pending[k][i].kind == SO_LETTER_KIND_SYSTEM)
                l = &pending[k][i];
    if (!l) {
        if (pending_count[k] == PENDING_MAX)
            panic("system letter queue overflow");
        l = &pending[k][pending_count[k]++];
    }
    l->type = type;
    l->kind = kind;
    l->len = len;
    memcpy(l->payload, p, len);
}

static void send_to(unsigned k, u16 type, const void *p, u32 len)
{
    send_letter(k, SO_LETTER_KIND_SYSTEM, type, p, len);
}

void time_send_system(unsigned k, u16 type, const void *p, u32 len)
{
    if (k < 3 && k != SO_KERNEL_TIME)
        send_to(k, type, p, len);
}

/* Answers from the machinery wait here until the recorder journals them. */
#define ANSWER_BOX 16
static struct j_answer answer_box[ANSWER_BOX];
static volatile u64 answer_head, answer_tail;

void time_post_answer(u32 id, const u8 *p, u32 len)
{
    while (answer_head - __atomic_load_n(&answer_tail, __ATOMIC_ACQUIRE) == ANSWER_BOX)
        cpu_relax();
    struct j_answer *a = &answer_box[answer_head % ANSWER_BOX];
    a->id = id;
    a->len = len > sizeof a->bytes ? (u32)sizeof a->bytes : len;
    memcpy(a->bytes, p, a->len);
    __atomic_store_n(&answer_head, answer_head + 1, __ATOMIC_RELEASE);
    ho_send_ipi(ptable->parts[SO_KERNEL_TIME].apic_ids[1], SO_VEC_WAKE);
}

/* The timer value of the executor at its last heartbeat step (spec section 3). */
volatile u64 heartbeat_step_tick;
static void heartbeat_step(void) { heartbeat_step_tick = cpu_ctr[0].timer; }

/* Sender side: reset requests, space notices, data burst and stream. */
static void effects_send(void)
{
    for (unsigned k = 1; k < 3; k++) {
        struct ring *r = &out_ring[k];
        if (ring_sender_reset_poll(r))
            kprintf("RESET ring=time->%s epoch=%u\n", kname(k), r->h->epoch);
        ring_space_seen(r, &EFFECTS->space_seen[k]);
        if (ptable->parts[k].state != SO_PART_RUNNING)
            continue;
        if (!pending_flush(k))
            continue;
        /* 1000 data letters as fast as the ring takes them (the ring holds
           256, so the burst always meets a full ring), then a steady stream
           of one letter per tick */
        u8 buf[SO_DATA_PAYLOAD];
        while (EFFECTS->data_sent[k] < SO_DATA_LETTERS) {
            u64 seq = r->h->next_seq;
            for (u32 i = 0; i < SO_DATA_PAYLOAD; i++)
                buf[i] = (u8)(seq + i);
            if (ring_send(r, SO_LETTER_KIND_SYSTEM, SO_TYPE_DATA, buf, SO_DATA_PAYLOAD, TIME_GENERATION)) {
                EFFECTS->data_full_waits[k]++;
                break;
            }
            self_status->sent[k]++;
            if (++EFFECTS->data_sent[k] == SO_DATA_LETTERS)
                kprintf("SENT from=time to=%s data=%lu full_waits=%lu\n", kname(k), EFFECTS->data_sent[k],
                        EFFECTS->data_full_waits[k]);
        }
        if (EFFECTS->data_sent[k] == SO_DATA_LETTERS) {
            for (int n = 0; n < 4 && EFFECTS->stream_sent[k] < st.ticks; n++) {
                u64 v = EFFECTS->stream_sent[k];
                if (ring_send(r, SO_LETTER_KIND_SYSTEM, SO_TYPE_STREAM, &v, sizeof v, TIME_GENERATION))
                    break;
                self_status->sent[k]++;
                EFFECTS->stream_sent[k]++;
            }
        }
        ho_send_ipi(ptable->parts[k].wake_apic, SO_VEC_LETTER);
    }
}

static void effects_tick(void)
{
    effects_send();
    if (st.ticks % SO_TICK_HZ == 0) {
        heartbeat_step();
        self_status->hears = st.hears;
        struct so_heartbeat hb = {st.beat, st.hears, TIME_GENERATION};
        for (unsigned k = 1; k < 3; k++)
            if (ptable->parts[k].state == SO_PART_RUNNING)
                send_to(k, SO_TYPE_HEARTBEAT, &hb, sizeof hb);
        for (unsigned k = 0; k < 3; k++) {
            self_status->received[k] = st.peer[k].letters;
            self_status->errors[k] = st.peer[k].corrupt + st.peer[k].data_bad;
            self_status->resets[k] = st.peer[k].resyncs;
        }
        kprintf("HB kernel=time t=%lu beat=%lu hears=time%s%s\n", st.ticks / SO_TICK_HZ, st.beat,
                (st.hears & 2) ? ",graph" : "", (st.hears & 4) ? "," SELFOS_THIRD : "");
        kprintf("STAT kernel=time t=%lu recv_graph=%lu recv_table=%lu sent_graph=%lu sent_table=%lu "
                "stream_graph=%lu stream_table=%lu seq_graph=%lu seq_table=%lu\n",
                st.ticks / SO_TICK_HZ, st.peer[1].letters, st.peer[2].letters, self_status->sent[1],
                self_status->sent[2], st.peer[1].stream, st.peer[2].stream, st.peer[1].last_seq, st.peer[2].last_seq);
    }
}

static int deaf;

static void do_halt(void)
{
    char hx[65];
    hex32((const u8 *)self_status->published_hash, hx);
    kprintf("HALT kernel=time index=%lu hash=%s\n", self_status->published_index, hx);
    self_status->state = SO_STATE_HALTED;
    WRITE_ONCE(halt_req, 1);
    ho_send_ipi(ptable->parts[SO_KERNEL_TIME].apic_ids[1], SO_VEC_WAKE);
    for (u64 i = 0; i < 100000000 && !READ_ONCE(halt_ack); i++)
        cpu_relax();
    halt_forever(); /* cli; hlt */
}

static void effects(const struct jentry *e)
{
    switch (e->type) {
    case J_WORK: {
        const struct work *w = (const void *)e->payload;
        if (w->cpu == 0) execute_work(w);
        break;
    }
    case J_RESULT: {
        const struct work *w = (const void *)e->payload;
        kprintf("WORK kernel=time id=%lu cpu=%u result=%lx count0=%lu count1=%lu hash=%lx\n",
                w->id, w->cpu, w->result, st.work_count[0], st.work_count[1], st.work_hash);
        break;
    }
    case J_TICK:
        effects_tick();
        /* what the protocol module asked for in this entry */
        for (unsigned i = 0; i < proto_nout; i++)
            if (proto_out[i].to < 3 && proto_out[i].to != SO_KERNEL_TIME &&
                ptable->parts[proto_out[i].to].state == SO_PART_RUNNING)
                send_letter(proto_out[i].to, SO_LETTER_KIND_PROTOCOL, 0, proto_out[i].bytes, proto_out[i].len);
        for (unsigned i = 0; i < proto_nreq; i++)
            if (machine_submit(&proto_req[i]))
                kprintf("MACHINE kernel=time request %u refused: queue full\n", proto_req[i].id);
        proto_nout = proto_nreq = 0;
        machine_poll();
        break;
    case J_IPI:
        effects_send();
        break;
    case J_LETTER: {
        const struct so_letter *h = (const void *)e->payload;
        const struct peer_state *p = &st.peer[h->src % 3];
        if (h->kind == SO_LETTER_KIND_SYSTEM && h->type == SO_TYPE_DATA && p->data == SO_DATA_LETTERS)
            kprintf("LETTERS from=%s to=time data=%lu bad=%lu corrupt=%lu\n", kname(h->src), p->data, p->data_bad,
                    p->corrupt);
        if (h->kind == SO_LETTER_KIND_SYSTEM && h->type == SO_TYPE_CORRUPT) {
            const struct so_corrupt_report *c = (const void *)(e->payload + sizeof *h);
            kprintf("REPORT kernel=time from=%s ring=%s->%s reason=%u epoch=%u seq=%lu\n", kname(h->src),
                    kname(c->ring_src), kname(c->ring_dst), c->reason, c->epoch, c->seq);
        }
        /* a time whose protocol module is down answers nobody either: the
           other kernels judge it deaf and replace it as the leader */
        if (h->kind == SO_LETTER_KIND_SYSTEM && h->type == SO_TYPE_MACHINE_REQ && !deaf && !protocol_down())
            machine_serve(e->payload + sizeof *h, h->payload_len);
        if (h->kind == SO_LETTER_KIND_SYSTEM && h->type == SO_TYPE_MACHINE_ANS &&
            h->payload_len >= sizeof(struct so_machine_header)) {
            const struct so_machine_header *mh = (const void *)(e->payload + sizeof *h);
            if (mh->origin == SO_KERNEL_TIME) machine_forwarded_done(mh->request);
        }
        if (h->kind == SO_LETTER_KIND_SYSTEM && h->type == SO_TYPE_BOOT)
            kprintf("PEER kernel=time peer=%s gen=%u booted\n", kname(h->src), h->sender_gen);
        break;
    }
    case J_CORRUPT: {
        const struct j_ring *r = (const void *)e->payload;
        kprintf("CORRUPT kernel=time ring=%s->time reason=%u epoch=%u\n", kname(r->src), r->reason, r->epoch);
        struct so_corrupt_report c = {r->src, SO_KERNEL_TIME, (u8)r->reason, 0, r->epoch,
                                      in_ring[r->src % 3].c->last_seq};
        unsigned to = third(r->src, SO_KERNEL_TIME);
        if (ptable->parts[to].state != SO_PART_RUNNING || !alive(&st.peer[to]))
            to = r->src; /* third kernel not running or silent: report over the reverse ring */
        send_to(to, SO_TYPE_CORRUPT, &c, sizeof c);
        ho_send_ipi(ptable->parts[r->src % 3].wake_apic, SO_VEC_LETTER);
        break;
    }
    case J_RESYNC: {
        const struct j_ring *r = (const void *)e->payload;
        kprintf("RESYNC kernel=time ring=%s->time epoch=%u\n", kname(r->src), r->epoch);
        break;
    }
    }
    if (st.cmd == CMD_RESTART_GRAPH) {
        if (ptable->leader != SO_KERNEL_TIME) {
            kprintf("RESTART kernel=graph refused: time is not the leader\n");
        } else {
            kprintf("RESTART kernel=graph gen=%u begin\n", st.cmd_arg);
            i32 rc = partition_restart(SO_KERNEL_GRAPH, st.cmd_arg, SO_BOOT_BY_LEADER);
            kprintf("RESTART kernel=graph gen=%u rc=%d\n", st.cmd_arg, rc);
        }
    } else if (st.cmd == CMD_HALT) {
        do_halt();
    } else if (st.cmd == CMD_WEDGE) {
        /* test of the liveness rule: the main loop stops with interrupts on;
           the timer interrupt keeps arriving but must not advance the beat */
        kprintf("WEDGE kernel=time main loop spins with interrupts enabled\n");
        irq_on();
        for (;;)
            cpu_relax();
    } else if (st.cmd == CMD_DEAF) {
        /* test of the deaf-leader rule: time keeps beating and folding but
           no longer serves the machine requests of the other kernels */
        deaf = 1;
        kprintf("DEAF kernel=time machine requests of the other kernels are dropped from now on\n");
    } else if (st.cmd == CMD_PTRAP) {
        kprintf("PTRAP kernel=time the protocol module's next step faults\n");
    } else if (st.cmd == CMD_STAT) {
        kprintf("STATE kernel=time entries=%lu ticks=%lu beat=%lu\n", st.entries, st.ticks, st.beat);
    } else if (st.cmd == CMD_USER && !replaying) {
        /* the user's work runs once, live; a replay of the journal sees
           the line but does not run it again */
        user_line((const char *)user);
    }
}

/* ---- executor CPU ---- */
/* The executor's place in the journal: a slot and an offset inside it. */
struct cursor {
    unsigned slot;
    u64 off;
};

static const struct jentry *cursor_entry(const struct cursor *c)
{
    const struct jentry *e = (const struct jentry *)(SEG(c->slot) + c->off);
    if (c->off + sizeof *e > JOURNAL_SEGMENT_SIZE || e->magic != J_MAGIC ||
        c->off + align8(sizeof *e + e->len) > JOURNAL_SEGMENT_SIZE || e->crc != crc32c(0, e->payload, e->len))
        panic("journal entry damaged");
    return e;
}

/* past an entry; a J_CHECKPOINT entry ends its segment */
static void cursor_next(struct cursor *c, const struct jentry *e)
{
    if (e->type == J_CHECKPOINT) {
        u64 number;
        memcpy(&number, e->payload, sizeof number);
        c->slot = (unsigned)(number % JOURNAL_SEGMENTS);
        c->off = 0;
    } else
        c->off += align8(sizeof *e + e->len);
}

void boot_start_others(void);
void boot_release_recorder(void);

void executor_main(const struct so_bootinfo *bi, int cold)
{
    (void)bi;
    pages_init();
    pages_check();
    u32 executor_timer = lapic_calibrate(boot_pm_port());
    ho_lapic_timer(SO_VEC_TIMER, executor_timer / SO_TICK_HZ, 1);
    wasm_check();
    replay_tail = cold ? 0 : JHDR->count;
    for (unsigned k = 1; k < 3; k++) {
        ring_open(&out_ring[k], SO_KERNEL_TIME, (u8)k);
        ring_open(&in_ring[k], (u8)k, SO_KERNEL_TIME);
    }
    struct cursor cur = {0, 0};
    memset(&st, 0, sizeof st);
    /* with a lineage disk every kernel runs the protocol module (spec section 10) */
    int disk = 0;
    for (unsigned i = 0; i < ptable->ndevice; i++)
        if (ptable->devices[i].type == SO_DEV_VIRTIO_BLK) disk = 1;
    const struct so_image *pm = image_find(ptable, (u8)SO_IMAGE_PROTOCOL, 1);
    if (disk && pm) {
        wasm_replay_mode(!cold, 1);
        int rc = protocol_open((const u8 *)pm->base, (u32)pm->size, 0);
        kprintf("PROTOCOL kernel=time start rc=%d bytes=%lu\n", rc, pm->size);
    }
    if (cold) {
        memset((void *)JOURNAL_BASE, 0, 0x2000);
        for (unsigned i = 0; i < JOURNAL_SEGMENTS; i++) {
            CKPT(i)->valid = 0;
            JHDR->number[i] = ~0ull;
        }
        JHDR->number[0] = 0;
        JHDR->first[0] = 0;
        JHDR->magic = JHDR_MAGIC;
        /* the first segment starts from the state of the cold boot */
        replaying = 1;
        checkpoint_save(0);
        replaying = 0;
        for (unsigned k = 1; k < 3; k++)
            ring_sender_init(&out_ring[k]);
        self_status->state = SO_STATE_RUNNING;
        boot_start_others();
    } else {
        if (JHDR->magic != JHDR_MAGIC)
            panic("restart without a journal");
        self_status->state = SO_STATE_REPLAYING;
        /* a move to the next segment that a halt cut short */
        if (JHDR->switching) {
            if (JHDR->count > JHDR->switching - 1) j_switch();
            else JHDR->switching = 0;
        }
        u64 target = self_status->published_index;
        u8 want[32], got[32];
        for (int i = 0; i < 32; i++)
            want[i] = self_status->published_hash[i];
        /* the latest checkpoint at or before the published index whose
           segment is still in place; a damaged one gives way to the one before */
        int slot = -1;
        for (unsigned i = 0; i < JOURNAL_SEGMENTS; i++)
            if (checkpoint_usable(i, target) && (slot < 0 || CKPT(i)->index > CKPT(slot)->index)) slot = (int)i;
        if (slot < 0)
            panic("no checkpoint to replay from");
        const struct jckpt *c = CKPT(slot);
        u64 t0 = rdtsc();
        replaying = 1;
        wasm_replay_mode(1, 1);
        memcpy(&st, c + 1, sizeof st);
        wasm_checkpoint_load((const u8 *)(c + 1) + align8(sizeof st), c->bytes - align8(sizeof st));
        if (JHDR->checkpointed < c->number) JHDR->checkpointed = c->number;
        u64 from = c->index;
        cur.slot = (unsigned)slot;
        cur.off = 0;
        u64 n = st.entries;
        while (n < target && n < JHDR->count) {
            const struct jentry *e = cursor_entry(&cur);
            fold(e);
            if (e->type == J_CHECKPOINT) checkpoint_at(e);
            cursor_next(&cur, e);
            n++;
        }
        replaying = 0;
        u64 ms = (rdtsc() - t0) / machine_tsc_per_ms();
        state_hash(got);
        char hw[65], hg[65];
        hex32(want, hw);
        hex32(got, hg);
        for (int i = 0; i < 32; i++)
            self_status->replay_hash[i] = got[i];
        self_status->replay_index = n;
        kprintf("REPLAY kernel=time entries=%lu journal=%lu published=%s replayed=%s match=%s checkpoint=%lu "
                "segment=%lu ms=%lu\n", n, JHDR->count, hw, hg, (n == target && !memcmp(want, got, 32)) ? "yes" : "no",
                from, c->number, ms);
        for (unsigned k = 1; k < 3; k++)
            ring_sender_init(&out_ring[k]);
        self_status->state = SO_STATE_RUNNING;
        /* tell every running peer that the rings restart (spec section 2) */
        for (unsigned k = 1; k < 3; k++)
            if (ptable->parts[k].state == SO_PART_RUNNING)
                send_to(k, SO_TYPE_BOOT, 0, 0);
    }
    /* Recover a dispatch whose completion was not committed before the halt.
       The folded state knows the dispatch in flight at the published index;
       the committed tail past it is inspected too, to avoid issuing a
       completion twice. Effects for unconsumed CPU-0 dispatches will run in
       the normal loop below. */
    work_inflight = st.pending.id != 0;
    dispatch = st.pending;
    work_sequence = st.pending.id ? st.pending.id : st.work_count[0] + st.work_count[1];
    completion_ready = 0;
    u64 dispatch_index = st.entries, last_tick = st.ticks;
    struct cursor scan = cur;
    for (u64 i = st.entries; i < JHDR->count; i++) {
        const struct jentry *e = cursor_entry(&scan);
        if (e->type == J_TICK) last_tick = ((const struct j_tick *)(const void *)e->payload)->tick;
        if (e->type == J_WORK) {
            memcpy(&dispatch, e->payload, sizeof dispatch);
            work_sequence = dispatch.id;
            dispatch_index = i + 1;
            work_inflight = 1;
        } else if (e->type == J_RESULT) work_inflight = 0;
        cursor_next(&scan, e);
    }
    if (work_inflight && dispatch.cpu == 0 && dispatch_index <= st.entries)
        execute_work(&dispatch);
    recorder_tick_base = last_tick;
    rec_lt = JHDR->count;
    /* the leader owns the lineage disk; after a cold UEFI boot it also
       records what the loader did with the marks */
    machine_init(cold && uefi_boot ? &boot_state : 0);
    machine_check_protocol();
    /* requests the module still waits for after a restart wait here for
       their answer or are given up (shared/machine/machinery.h) */
    if (!cold) protocol_adopt_dispatched();
    boot_release_recorder();

    for (;;) {
        irq_off();
        int did = 0;
        while (st.entries < READ_ONCE(JHDR->count)) {
            barrier();
            const struct jentry *e = cursor_entry(&cur);
            fold(e);
            publish();
            if (e->type == J_CHECKPOINT) checkpoint_at(e);
            effects(e);
            cursor_next(&cur, e);
            did = 1;
        }
        if (!did)
            wait_irq();
    }
}

/* ---- recorder CPU ---- */
static struct rx rxbuf;
static u8 jbuf[sizeof(struct so_letter) + SO_LETTER_MAX_PAYLOAD];
static u8 snapshot_chunk[4100];

/* Shared snapshots are external inputs too. The recorder commits their bytes
   before the executor can restore them; replay never reads a live peer slot. */
static int record_module_snapshot(u64 *seen)
{
    const struct so_snapshot *latest = 0;
    u64 sequence = *seen;
    for (unsigned i = 0; i < 2 * SO_KERNEL_COUNT; i++) {
        const struct so_snapshot *s = (const void *)(uintptr_t)(SO_CONTEXT_BASE + i * SO_SNAPSHOT_SLOT_SIZE);
        u64 n = __atomic_load_n(&s->sequence, __ATOMIC_ACQUIRE);
        if (s->magic == SO_SNAPSHOT_MAGIC && n > sequence) { latest = s; sequence = n; }
    }
    if (!latest) return 0;
    *seen = sequence;
    if (latest->source == SO_KERNEL_TIME) return 0;
    if (latest->phase != SO_SNAPSHOT_TRANSFER || latest->target != SO_KERNEL_TIME) {
        j_append(J_MODULE_OWNER, latest, sizeof *latest);
        return 1;
    }
    if (latest->debt_bytes != sizeof(struct so_module_debt) ||
        latest->memory_bytes > SO_SNAPSHOT_SLOT_SIZE - sizeof *latest - latest->debt_bytes)
        panic("peer snapshot size");
    u32 length = sizeof *latest + latest->debt_bytes + latest->memory_bytes;
    for (u32 offset = 0; offset < length;) {
        u32 n = length - offset;
        if (n > 4096) n = 4096;
        memcpy(snapshot_chunk, &offset, 4);
        memcpy(snapshot_chunk + 4, (const u8 *)latest + offset, n);
        j_append(J_MODULE_DATA, snapshot_chunk, (u16)(n + 4));
        offset += n;
    }
    if (__atomic_load_n(&latest->sequence, __ATOMIC_ACQUIRE) != sequence)
        panic("peer changed frozen transfer");
    j_append(J_MODULE_COMMIT, &sequence, sizeof sequence);
    return 1;
}

/*
 * The first data burst of each peer is held back until that peer's ring is
 * full. A sender of 1000 data letters always overfills the ring (it holds
 * about 290), but a receiver that drains faster than the sender writes may
 * never let it fill, and then the full-ring path (sender waits, receiver
 * frees space and sends a space notice, sender resumes) goes untested
 * (tests/m0.py check 2b). So the recorder takes the letters before the
 * first data letter as usual, then leaves the data letters in the ring
 * until the sender marks the ring as waiting, or until BURST_HOLD_TICKS
 * have passed since the first held data letter. The hold happens once per
 * peer per boot of time, at most for two seconds, and never delays a
 * letter that is not behind a data letter of that first burst.
 */
#define BURST_HOLD_TICKS (2 * SO_TICK_HZ)
static u64 burst_hold_from[3];
static u8 burst_hold_done[3];

static int burst_hold(unsigned k, struct ring *r, u64 tick)
{
    if (burst_hold_done[k])
        return 0;
    if (!ring_next_is_data(r))
        return 0;
    if (!burst_hold_from[k])
        burst_hold_from[k] = tick ? tick : 1;
    if (READ_ONCE(r->h->waiting) || tick - burst_hold_from[k] >= BURST_HOLD_TICKS) {
        burst_hold_done[k] = 1;
        return 0;
    }
    return 1;
}

void recorder_main(void)
{
    u32 tps = lapic_calibrate((u16)({
        u16 port = 0;
        for (unsigned i = 0; i < ptable->ndevice; i++)
            if (ptable->devices[i].type == SO_DEV_PMTIMER)
                port = ptable->devices[i].port;
        port;
    }));
    lapic_ticks_per_s = tps;
    for (unsigned k = 1; k < 3; k++)
        ring_open(&in_ring[k], (u8)k, SO_KERNEL_TIME);
    u64 tick = recorder_tick_base;
    struct cpu_counters *ctr = &cpu_ctr[1];
    u64 seen_timer = ctr->timer, seen_letter = ctr->letter_ipi, seen_wake = ctr->wake_ipi;
    u32 exec_apic = ptable->parts[SO_KERNEL_TIME].apic_ids[0];
    ho_lapic_timer(SO_VEC_TIMER, tps / SO_TICK_HZ, 1);
    if (work_inflight && dispatch.cpu == 1) execute_work(&dispatch);
    u64 work_tick = tick / SO_TICK_HZ;
    u64 snapshot_seen = 0;
    for (;;) {
        irq_off();
        int appended = 0;
        if (READ_ONCE(halt_req)) {
            WRITE_ONCE(halt_ack, 1);
            halt_forever();
        }
        appended |= j_next_segment();
        appended |= record_module_snapshot(&snapshot_seen);
        u64 t = ctr->timer;
        while (seen_timer != t) {
            seen_timer++;
            struct j_tick jt;
            memset(&jt, 0, sizeof jt);
            jt.tick = ++tick;
            for (int k = 0; k < 3; k++) {
                volatile struct so_status *s = (void *)(SO_STATUS_BASE + 0x1000ull * k);
                jt.beat_word[k] = s->beat;
                jt.state_word[k] = s->state;
            }
            j_append(J_TICK, &jt, sizeof jt);
            appended = 1;
        }
        u8 sb[32];
        u16 nb = 0;
        int c;
        while (nb < sizeof sb && (c = serial_getc()) >= 0)
            sb[nb++] = (u8)c;
        if (nb) {
            j_append(J_SERIAL, sb, nb);
            appended = 1;
        }
        u64 l = ctr->letter_ipi, w = ctr->wake_ipi;
        if (l != seen_letter || w != seen_wake) {
            u32 v[2] = {(u32)(l - seen_letter), (u32)(w - seen_wake)};
            seen_letter = l;
            seen_wake = w;
            j_append(J_IPI, v, sizeof v);
            appended = 1;
        }
        for (unsigned k = 1; k < 3; k++) {
            struct ring *r = &in_ring[k];
            int consumed = 0;
            for (int n = 0; n < 64; n++) {
                if (burst_hold(k, r, tick))
                    break;
                int rc = ring_recv(r, &rxbuf);
                if (rc == RX_EMPTY)
                    break;
                appended = 1;
                if (rc == RX_OK) {
                    memcpy(jbuf, &rxbuf.hdr, sizeof rxbuf.hdr);
                    memcpy(jbuf + sizeof rxbuf.hdr, rxbuf.payload, rxbuf.hdr.payload_len);
                    j_append(J_LETTER, jbuf, (u16)(sizeof rxbuf.hdr + rxbuf.hdr.payload_len));
                    consumed = 1;
                } else {
                    struct j_ring jr = {(u8)k, {0}, rc == RX_CORRUPT ? rxbuf.reason : 0,
                                        rc == RX_CORRUPT ? r->c->epoch : rxbuf.hdr.epoch, 0};
                    j_append(rc == RX_CORRUPT ? J_CORRUPT : J_RESYNC, &jr, sizeof jr);
                    if (rc == RX_CORRUPT) {
                        ho_send_ipi(ptable->parts[k].wake_apic, SO_VEC_LETTER);
                        break;
                    }
                    consumed = 1;
                }
            }
            if (consumed && ring_space_notice(r))
                ho_send_ipi(ptable->parts[k].wake_apic, SO_VEC_LETTER);
        }
        while (answer_tail != __atomic_load_n(&answer_head, __ATOMIC_ACQUIRE)) {
            const struct j_answer *a = &answer_box[answer_tail % ANSWER_BOX];
            j_append(J_ANSWER, a, (u16)(8 + a->len));
            __atomic_store_n(&answer_tail, answer_tail + 1, __ATOMIC_RELEASE);
            appended = 1;
        }
        if (work_inflight && __atomic_load_n(&completion_ready, __ATOMIC_ACQUIRE)) {
            j_append(J_RESULT, &completed, sizeof completed);
            completion_ready = 0;
            work_inflight = 0;
            appended = 1;
        }
        if (!work_inflight && tick / SO_TICK_HZ != work_tick) {
            work_tick = tick / SO_TICK_HZ;
            work_sequence++;
            dispatch = (struct work){work_sequence, tick, 0, (u32)(work_sequence & 1), 0};
            j_append(J_WORK, &dispatch, sizeof dispatch);
            work_inflight = 1;
            /* Execute from the committed dispatch, with completion itself
               becoming another journal entry on the next recorder iteration. */
            if (dispatch.cpu == 1) execute_work(&dispatch);
            appended = 1;
        }
        if (appended)
            ho_send_ipi(exec_apic, SO_VEC_WAKE);
        else
            wait_irq();
    }
}
