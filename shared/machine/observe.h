/* The journal of the user's work, the diversity archive and condensed tasks
   (design 6.9 and 6.12, shared/spec.md section 13a). Included by models.h.

   The leader, which owns the lineage disk, keeps the journal in a ring on
   that disk; other kernels send it what they observed as machine requests.
   The owner also keeps the archive of the rounds the models wrote, read from
   the lineage as records are appended: per function, the design approaches
   (archive cells) of the accepted generations, the technique each round's
   author chose, and the techniques that are taboo for the current cycle.
   Kernels ask the owner for the archive's text before they write or review.

   Once an hour, and on request, the leader condenses the journal into tasks
   with its own model: the model sees a deterministic summary of the requests
   and the journal's data texts only inside an escaped <data> block, and a
   task it proposes becomes a TASK record only when it passes the protected-
   area check (protect.h). */
#ifndef SELFOS_MACHINE_OBSERVE_H
#define SELFOS_MACHINE_OBSERVE_H
#include "secrets.h"
#include "protect.h"

#define OBS_RING (SO_DISK_OBSERVE_SECTORS * 2u) /* entries */
#define MACH_INTERNAL 0xF0000000u               /* request ids of the machinery's own requests */
enum { MOP_OBSERVE = 6, MOP_CONDENSE = 7, MOP_ARCHIVE = 8 };

static uint64_t model_tsc_per_ms(void);
static inline uint64_t obs_rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
static uint64_t obs_now_ms(void) { return obs_rdtsc() / model_tsc_per_ms(); }

/* ---- the journal, at the owner ---- */
struct obs_state {
    int open;
    struct so_observation *ring; /* OBS_RING entries, as on the disk */
    uint32_t seq;                /* the last kept entry */
    uint64_t base_ms, opened_ms; /* the journal's clock continues across owners */
    int off;                     /* the user said "don't record what I do" */
    uint32_t dropped;
    uint64_t condensed_ms, last_load_ms;
    int condense_wanted;
};
static struct obs_state obs;

static uint64_t obs_clock(void) { return obs.base_ms + (obs_now_ms() - obs.opened_ms); }

/* read the ring back from the disk; called when this kernel opens the disk */
static void obs_open(void)
{
    if (!obs.ring) obs.ring = mach_pages(OBS_RING * SO_OBS_SIZE / 4096);
    if (!obs.ring) return;
    obs.seq = 0;
    obs.base_ms = 0;
    obs.off = 0;
    uint64_t off_ms = 0;
    for (uint32_t s = 0; s < SO_DISK_OBSERVE_SECTORS; s += 8) {
        if (disk_read(SO_DISK_OBSERVE_LBA + s, owner.buf, 8)) return;
        mach_copy((uint8_t *)obs.ring + (uint64_t)s * MACH_SECTOR, owner.buf, 8 * MACH_SECTOR);
    }
    for (uint32_t i = 0; i < OBS_RING; i++) {
        struct so_observation *o = &obs.ring[i];
        if (o->magic != SO_OBS_MAGIC || o->len > SO_OBS_TEXT || o->crc != mach_crc32c(o->text, o->len)) {
            mach_zero(o, sizeof *o);
            continue;
        }
        if (o->seq > obs.seq) obs.seq = o->seq;
        if (o->t_ms > obs.base_ms) obs.base_ms = o->t_ms;
        if (o->kind == SO_OBS_SWITCH && o->t_ms >= off_ms) {
            off_ms = o->t_ms;
            obs.off = o->len == 3 && o->text[0] == 'o' && o->text[1] == 'f';
        }
    }
    obs.opened_ms = obs_now_ms();
    obs.condensed_ms = obs.last_load_ms = obs_clock();
    obs.open = 1;
    mach_print("JOURNAL kernel=%s open entries_to=%u recording=%s\n", mach_kname(MACH_SELF), obs.seq,
               obs.off ? "off" : "on");
}

/* keep one entry: filter its text, put it into the ring and onto the disk */
static int obs_keep(unsigned kind, const char *text, uint32_t n)
{
    if (!obs.open) return -(int32_t)SO_LINEAGE_EIO;
    if (kind < SO_OBS_REQUEST || kind > SO_OBS_SWITCH) return -22;
    if (obs.off && kind != SO_OBS_SWITCH) { obs.dropped++; return 0; }
    char t[SO_OBS_TEXT + 1];
    if (n > SO_OBS_TEXT) n = SO_OBS_TEXT;
    mach_copy(t, text, n);
    t[n] = 0;
    n = (uint32_t)secret_filter(t, n, sizeof t);
    uint32_t seq = obs.seq + 1, i = (seq - 1) % OBS_RING;
    struct so_observation *o = &obs.ring[i];
    mach_zero(o, sizeof *o);
    o->magic = SO_OBS_MAGIC;
    o->seq = seq;
    o->t_ms = obs_clock();
    o->kind = (uint16_t)kind;
    o->len = (uint16_t)n;
    mach_copy(o->text, t, n);
    o->crc = mach_crc32c(o->text, n);
    /* the sector that holds the entry, written whole */
    uint32_t sector = i / 2;
    mach_copy(owner.sector, (uint8_t *)obs.ring + (uint64_t)sector * MACH_SECTOR, MACH_SECTOR);
    if (disk_write(SO_DISK_OBSERVE_LBA + sector, owner.sector, 1)) return -(int32_t)SO_LINEAGE_EIO;
    obs.seq = seq;
    if (kind == SO_OBS_SWITCH) obs.off = n == 3 && t[0] == 'o' && t[1] == 'f';
    mach_print("JOURNAL kernel=%s keep seq=%u kind=%u bytes=%u\n", mach_kname(MACH_SELF), seq, kind, n);
    return 0;
}

/* the load of the machine, once a minute, from the kernels' status pages */
static void obs_load(void)
{
    if (!obs.open || obs_clock() - obs.last_load_ms < 60000) return;
    obs.last_load_ms = obs_clock();
    static uint64_t last_beat[3], last_rx[3];
    char t[160], *d = t, *e = t + sizeof t;
    d = mcat(d, e, "load");
    for (unsigned k = 0; k < 3; k++) {
        const volatile struct so_status *s = (const volatile void *)(uintptr_t)(SO_STATUS_BASE + 0x1000ull * k);
        uint64_t rx = s->received[0] + s->received[1] + s->received[2];
        d = mcat(d, e, " ");
        d = mcat(d, e, mach_kname(k));
        d = mcat(d, e, "_beats=");
        d = mcat_u(d, e, (uint32_t)(s->beat - last_beat[k]));
        d = mcat(d, e, " ");
        d = mcat(d, e, mach_kname(k));
        d = mcat(d, e, "_letters=");
        d = mcat_u(d, e, (uint32_t)(rx - last_rx[k]));
        last_beat[k] = s->beat;
        last_rx[k] = rx;
    }
    d = mcat(d, e, " lineage_records=");
    d = mcat_u(d, e, owner.count);
    obs_keep(SO_OBS_LOAD, t, (uint32_t)(d - t));
}

/* ---- the archive, at the owner ---- */
#define ARCH_FN 24u
#define ARCH_ROUNDS 64u
struct arch_fn { char fn[48]; char cells[160]; };
#define ARCH_TASKS 32u
struct archive {
    struct arch_fn fn[ARCH_FN];
    unsigned nfn;
    /* the tasks in the lineage: their function and whether a round ended them */
    struct { uint32_t index; char fn[48]; int done; } t[ARCH_TASKS];
    unsigned nt;
    uint32_t round_task; /* the task of the open round, + 1 */
    /* the rounds the models wrote, in order: the chosen technique and the cell */
    struct { uint32_t round; char fn[48], technique[24], cell[24]; int accepted; } r[ARCH_ROUNDS];
    unsigned nr;
};
static struct archive arch;

static const char *arch_field(const char *s, size_t n, const char *key, char *out, size_t cap)
{
    const char *v;
    size_t len = prot_field(s, n, key, &v);
    if (!v) { out[0] = 0; return 0; }
    if (len >= cap) len = cap - 1;
    mach_copy(out, v, len);
    out[len] = 0;
    return out;
}

static unsigned arch_round(uint32_t round)
{
    for (unsigned i = 0; i < arch.nr; i++)
        if (arch.r[i].round == round) return i;
    if (arch.nr == ARCH_ROUNDS) { /* forget the oldest */
        for (unsigned i = 1; i < ARCH_ROUNDS; i++) arch.r[i - 1] = arch.r[i];
        arch.nr--;
    }
    mach_zero(&arch.r[arch.nr], sizeof arch.r[0]);
    arch.r[arch.nr].round = round;
    return arch.nr++;
}

static int arch_has(const char *list, const char *w)
{
    size_t wl = mlen(w);
    for (const char *p = list; *p;) {
        const char *q = p;
        while (*q && *q != ' ') q++;
        if ((size_t)(q - p) == wl && mach_same(p, w, wl)) return 1;
        p = *q ? q + 1 : q;
    }
    return 0;
}

static void arch_reset(void) { mach_zero(&arch, sizeof arch); }

/* the patch of a TASK record's JSON parameters; its length, 0 if none */
static size_t task_patch(const struct so_lineage_record *r, const char **p)
{
    const char *s = (const char *)r->reason;
    size_t n = r->reason_length < sizeof r->reason ? r->reason_length : sizeof r->reason;
    static const char key[] = "\"patch\": \"";
    for (size_t i = 0; i + sizeof key - 1 < n; i++)
        if (mach_same(s + i, key, sizeof key - 1)) {
            size_t a = i + sizeof key - 1, b = a;
            while (b < n && s[b] != '"' && s[b] != '\\') b++;
            if (b == n || s[b] != '"') break;
            *p = s + a;
            return b - a;
        }
    *p = 0;
    return 0;
}

/* the archive learns from each record the owner appends or reads */
static void arch_absorb(const struct so_lineage_record *r)
{
    if (r->kind == SO_LIN_TASK && arch.nt < ARCH_TASKS) {
        const char *p;
        size_t n = task_patch(r, &p);
        arch.t[arch.nt].index = r->index;
        arch.t[arch.nt].done = 0;
        if (p) arch_field(p, n, "fn", arch.t[arch.nt].fn, sizeof arch.t[arch.nt].fn);
        else arch.t[arch.nt].fn[0] = 0;
        arch.nt++;
    }
    if (r->kind == SO_LIN_ROUND) {
        /* the protocol names the round's task as "task=INDEX" */
        const char *s = (const char *)r->reason;
        arch.round_task = 0;
        for (uint32_t i = 0; i + 5 < r->reason_length && i + 5 < sizeof r->reason; i++)
            if (mach_same(s + i, "task=", 5)) {
                uint32_t v = 0, j = i + 5;
                while (j < r->reason_length && s[j] >= '0' && s[j] <= '9') v = v * 10 + (uint32_t)(s[j++] - '0');
                if (j > i + 5) arch.round_task = v + 1;
                break;
            }
    }
    if (r->kind == SO_LIN_DECISION && r->decision != SO_DECIDE_ABORT && arch.round_task) {
        for (unsigned i = 0; i < arch.nt; i++)
            if (arch.t[i].index + 1 == arch.round_task) arch.t[i].done = 1;
        arch.round_task = 0;
    }
    const char *trust = (const char *)r->trust;
    size_t tn = r->trust_length < sizeof r->trust ? r->trust_length : sizeof r->trust;
    if (r->kind == SO_LIN_BUILD && r->decision == SO_ROLE_AUTHOR && tn > 6 && mach_same(trust, "model=", 6)) {
        unsigned i = arch_round(r->round);
        arch_field((const char *)r->reason, r->reason_length, "fn", arch.r[i].fn, sizeof arch.r[i].fn);
        /* "candidate K technique=T built=yes chosen" */
        for (size_t p = 0; p + 6 < tn; p++)
            if (mach_same(trust + p, " chosen", 7)) {
                size_t a = p;
                while (a > 0 && trust[a - 1] != '\n') a--;
                char tech[24];
                arch_field(trust + a, p - a, "technique", tech, sizeof tech);
                mach_copy(arch.r[i].technique, tech, sizeof tech);
                break;
            }
    }
    if (r->kind == SO_LIN_CHECK && tn > 6 && mach_same(trust, "model=", 6)) {
        unsigned i = arch_round(r->round);
        arch_field(trust, tn, "cell", arch.r[i].cell, sizeof arch.r[i].cell);
    }
    if (r->kind == SO_LIN_PROBATION && r->decision == SO_PROBATION_PASSED) {
        for (unsigned i = 0; i < arch.nr; i++)
            if (arch.r[i].round == r->round && arch.r[i].fn[0] && arch.r[i].cell[0] && !mach_same(arch.r[i].cell, "none", 5) && !arch.r[i].accepted) {
                arch.r[i].accepted = 1;
                unsigned f = 0;
                while (f < arch.nfn && !mach_same(arch.fn[f].fn, arch.r[i].fn, sizeof arch.fn[f].fn)) f++;
                if (f == arch.nfn && arch.nfn < ARCH_FN) {
                    mach_copy(arch.fn[f].fn, arch.r[i].fn, sizeof arch.fn[f].fn);
                    arch.fn[f].cells[0] = 0;
                    arch.nfn++;
                }
                if (f < arch.nfn && !arch_has(arch.fn[f].cells, arch.r[i].cell)) {
                    char *c = arch.fn[f].cells;
                    char *d = c + mlen(c), *e = c + sizeof arch.fn[f].cells;
                    if (d > c) d = mcat(d, e, " ");
                    mcat(d, e, arch.r[i].cell);
                }
            }
    }
}

/* a technique the authors chose in three rounds in a row is taboo for the
   next cycle (three rounds) */
static int arch_taboo(const char *tech)
{
    unsigned n = 0, k = 0;
    const char *last[6];
    for (unsigned i = arch.nr; i-- > 0 && n < 6;)
        if (arch.r[i].technique[0]) last[n++] = arch.r[i].technique;
    /* a streak that ended in the last three rounds bans the technique for
       the cycle that follows it */
    for (unsigned start = 0; start + 3 <= n; start++) {
        if (start > 2) break;
        int same = 1;
        for (k = start; k < start + 3; k++) same &= mach_same(last[k], tech, mlen(tech) + 1);
        if (same) return 1;
    }
    return 0;
}

/* the archive as text, for the models' prompts */
static uint32_t arch_text(char *out, uint32_t cap)
{
    char *d = out, *e = out + cap;
    d = mcat(d, e, "archive:");
    for (unsigned f = 0; f < arch.nfn; f++) {
        d = mcat(d, e, "\nfn=");
        d = mcat(d, e, arch.fn[f].fn);
        d = mcat(d, e, " cells=");
        d = mcat(d, e, arch.fn[f].cells);
    }
    d = mcat(d, e, "\ntaboo:");
    for (unsigned c = 0; c < SO_CONSTRAINT_COUNT; c++)
        if (arch_taboo(so_constraints[c].name)) {
            d = mcat(d, e, " ");
            d = mcat(d, e, so_constraints[c].name);
        }
    d = mcat(d, e, "\nrecent:");
    for (unsigned i = arch.nr > 6 ? arch.nr - 6 : 0; i < arch.nr; i++) {
        d = mcat(d, e, " ");
        d = mcat(d, e, arch.r[i].technique[0] ? arch.r[i].technique : "-");
    }
    return (uint32_t)(d - out);
}

/* ---- requests to the owner ---- */
static uint32_t obs_execute(uint32_t op, uint32_t arg, const uint8_t *bytes, uint32_t len, uint8_t *ans)
{
    int32_t status = 0;
    uint32_t n = 4;
    if (op == MOP_OBSERVE) status = obs_keep(arg, (const char *)bytes, len);
    else if (op == MOP_CONDENSE) obs.condense_wanted = 1;
    else if (op == MOP_ARCHIVE) n = 4 + arch_text((char *)ans + 4, SO_LINEAGE_RECORD_SIZE - 4);
    mach_copy(ans, &status, 4);
    return n;
}

/* the machinery's own requests: an id with MACH_INTERNAL set; their
   answers come back to internal_answer, not to the protocol module */
static uint32_t internal_seq;
static int internal_submit(uint32_t op, uint32_t arg, const void *bytes, uint32_t len)
{
    return mach_submit(MACH_INTERNAL | (++internal_seq & 0x0FFFFFFF), op, arg, 0, bytes, len);
}

static char arch_answer[SO_LINEAGE_RECORD_SIZE];
static int arch_ready; /* 0 asked, 1 the answer is in arch_answer */
static void internal_answer(uint32_t op, const uint8_t *ans, uint32_t n)
{
    if (op == MOP_ARCHIVE) {
        if (n < 4) n = 4;
        if (n > sizeof arch_answer) n = sizeof arch_answer;
        mach_copy(arch_answer, ans + 4, n - 4);
        arch_answer[n - 4 < sizeof arch_answer ? n - 4 : sizeof arch_answer - 1] = 0;
        arch_ready = 1;
    }
}

/* what a kernel observed: to the leader's journal */
static void obs_note(unsigned kind, const char *text, uint32_t n)
{
    if (n > SO_OBS_TEXT) n = SO_OBS_TEXT;
    if (internal_submit(MOP_OBSERVE, kind, text, n))
        mach_print("JOURNAL kernel=%s note dropped: request queue full\n", mach_kname(MACH_SELF));
}

/* ---- condensing the journal into tasks, at the leader ---- */
static int obs_writing; /* the machinery itself appends a condensed TASK */

/* the owner's rule for TASK records (record_rule): only condensed tasks of
   this machinery, between rounds, that pass the protected-area check */
static const char *task_rule(const struct so_lineage_record *r)
{
    if (!obs_writing) return "TASK is written by the user or by the leader's condensing";
    if (r->task_class != SO_TASK_CLASS_CONDENSED) return "a condensed task has the condensed class";
    if (owner.count && owner.head.sum_open) return "no task is condensed while a round is open";
    if (!r->kernel || r->kernel > 7) return "a task names the kernels it may target";
    const char *p;
    size_t n = task_patch(r, &p);
    if (!p) return "the task has no patch";
    const char *why = task_protected(p, n);
    return why;
}

/* one value of a "key=value" text */
static uint32_t obs_value(const char *s, size_t n, const char *key)
{
    const char *v;
    size_t l = prot_field(s, n, key, &v);
    uint32_t x = 0;
    for (size_t i = 0; v && i < l && v[i] >= '0' && v[i] <= '9'; i++) x = x * 10 + (uint32_t)(v[i] - '0');
    return x;
}

/* the phases of the last summary and the request each slows the most */
static struct { char phase[24], request[24]; } obs_phase[12];
static unsigned obs_nphase;

/* the deterministic summary of the requests in the journal, and its data
   texts inside one escaped block; 0 when the journal has no request */
static uint32_t obs_summary(char *out, char *end)
{
    struct { char name[24]; uint32_t count; uint64_t ms; char phase[6][24]; uint64_t pms[6]; unsigned np; } q[6];
    unsigned nq = 0, data = 0;
    uint64_t now = obs_clock(), keep = (uint64_t)SO_OBS_KEEP_DAYS * 86400000ull;
    mach_zero(q, sizeof q);
    for (uint32_t i = 0; i < OBS_RING; i++) {
        const struct so_observation *o = &obs.ring[i];
        if (o->magic != SO_OBS_MAGIC || o->kind != SO_OBS_REQUEST || now - o->t_ms > keep) continue;
        const char *t = (const char *)o->text, *v;
        size_t rl = prot_field(t, o->len, "request", &v);
        if (!v || !rl || rl > 23) continue;
        unsigned k = 0;
        while (k < nq && !(mlen(q[k].name) == rl && mach_same(q[k].name, v, rl))) k++;
        if (k == nq) {
            if (nq == 6) continue;
            mach_copy(q[k].name, v, rl);
            nq++;
        }
        q[k].count++;
        q[k].ms += obs_value(t, o->len, "ms");
        /* the phases: every "NAME_ms=" field */
        for (size_t a = 0; a + 4 < o->len; a++) {
            if (!(a == 0 || t[a - 1] == ' ')) continue;
            size_t b = a;
            while (b < o->len && t[b] != '=' && t[b] != ' ') b++;
            if (b >= o->len || t[b] != '=' || b - a < 4 || !mach_same(t + b - 3, "_ms", 3) || b - a - 3 > 23) continue;
            char ph[24];
            mach_zero(ph, sizeof ph);
            mach_copy(ph, t + a, b - a - 3);
            unsigned f = 0;
            while (f < q[k].np && !mach_same(q[k].phase[f], ph, sizeof ph)) f++;
            if (f == q[k].np) {
                if (f == 6) continue;
                mach_copy(q[k].phase[f], ph, sizeof ph);
                q[k].np++;
            }
            uint32_t x = 0;
            for (size_t c = b + 1; c < o->len && t[c] >= '0' && t[c] <= '9'; c++) x = x * 10 + (uint32_t)(t[c] - '0');
            q[k].pms[f] += x;
        }
    }
    if (!nq) return 0;
    obs_nphase = 0;
    for (unsigned k = 0; k < nq; k++)
        for (unsigned f = 0; f < q[k].np && obs_nphase < 12; f++) {
            unsigned i = 0;
            while (i < obs_nphase && !mach_same(obs_phase[i].phase, q[k].phase[f], 24)) i++;
            if (i < obs_nphase) continue; /* the first request that names it */
            mach_copy(obs_phase[i].phase, q[k].phase[f], 24);
            mach_copy(obs_phase[i].request, q[k].name, 24);
            obs_nphase++;
        }
    char *d = out;
    d = mcat(d, end, "Requests of the user in the journal, with the time each phase took in total:\n");
    for (unsigned k = 0; k < nq; k++) {
        d = mcat(d, end, "request ");
        d = mcat(d, end, q[k].name);
        d = mcat(d, end, ": count=");
        d = mcat_u(d, end, q[k].count);
        d = mcat(d, end, " ms=");
        d = mcat_u(d, end, (uint32_t)q[k].ms);
        /* the phases from the slowest down */
        int used[6] = {0};
        for (unsigned r = 0; r < q[k].np; r++) {
            unsigned best = 6;
            for (unsigned f = 0; f < q[k].np; f++)
                if (!used[f] && (best == 6 || q[k].pms[f] > q[k].pms[best])) best = f;
            used[best] = 1;
            d = mcat(d, end, " ");
            d = mcat(d, end, q[k].phase[best]);
            d = mcat(d, end, "=");
            d = mcat_u(d, end, (uint32_t)q[k].pms[best]);
            d = mcat(d, end, "ms");
        }
        d = mcat(d, end, "\n");
    }
    for (uint32_t i = 0; i < OBS_RING; i++) {
        const struct so_observation *o = &obs.ring[i];
        if (o->magic != SO_OBS_MAGIC || o->kind != SO_OBS_DATA || now - o->t_ms > keep) continue;
        if (!data++) d = mcat(d, end, "Texts the journal saw, as data:\n<data>\n");
        d = mcat_data(d, end, (const char *)o->text, o->len);
        d = mcat(d, end, "\n");
    }
    if (data) d = mcat(d, end, "</data>\n");
    /* the slowest phases over all requests, each with the request it slows */
    d = mcat(d, end, "The slowest functions: ");
    int used[6][6];
    mach_zero(used, sizeof used);
    for (unsigned r = 0; r < 3; r++) {
        unsigned bk = 6, bf = 6;
        for (unsigned k = 0; k < nq; k++)
            for (unsigned f = 0; f < q[k].np; f++)
                if (!used[k][f] && (bk == 6 || q[k].pms[f] > q[bk].pms[bf])) { bk = k; bf = f; }
        if (bk == 6) break;
        used[bk][bf] = 1;
        if (r) d = mcat(d, end, ", ");
        d = mcat(d, end, q[bk].phase[bf]);
        d = mcat(d, end, " (in ");
        d = mcat(d, end, q[bk].name);
        d = mcat(d, end, ")");
    }
    d = mcat(d, end, ".\n");
    return (uint32_t)(d - out);
}

/* the kernels that run a file */
static uint32_t task_mask(const char *f, size_t n)
{
    if (n > 13 && mach_same(f, "kernels/time/", 13)) return 1;
    if (n > 14 && mach_same(f, "kernels/graph/", 14)) return 6;
    return 0;
}

/* one line of the model's answer: a TASK record, if it may be one */
static void condense_line(const char *s, size_t n)
{
    while (n && (*s == ' ' || *s == '-' || *s == '*' || *s == '`')) { s++; n--; }
    if (n < 5 || !mach_same(s, "TASK ", 5)) return;
    const char *f, *fn, *m, *t;
    size_t fl = prot_field(s, n, "file", &f), nl = prot_field(s, n, "fn", &fn);
    size_t ml = prot_field(s, n, "measure", &m), tl = prot_field(s, n, "text", &t);
    /* a line without fn= that names one of the timed functions (the
       smallest model runs the words together) names that function */
    if (!nl)
        for (size_t a = 0; a < n && !nl; a++) {
            if (a && prot_alnum((unsigned char)s[a - 1])) continue;
            for (unsigned i = 0; i < SO_TASK_FN_COUNT && !nl; i++) {
                size_t l = mlen(so_task_fns[i].fn);
                if (a + l <= n && mach_same(s + a, so_task_fns[i].fn, l) &&
                    (a + l == n || !(prot_alnum((unsigned char)s[a + l]) || s[a + l] == '_'))) {
                    fn = s + a;
                    nl = l;
                }
            }
        }
    /* a function the requests time is defined in the file the prompt's map
       names: a line that names the function but mangles or leaves out the
       file gets the file from the same map */
    for (unsigned i = 0; nl && i < SO_TASK_FN_COUNT; i++) {
        size_t l = mlen(so_task_fns[i].fn);
        int listed_file = 0;
        for (unsigned k = 0; k < SO_TASK_FILES_COUNT && fl; k++)
            listed_file |= mlen(so_task_files[k]) == fl && mach_same(so_task_files[k], f, fl);
        if (l == nl && mach_same(so_task_fns[i].fn, fn, nl) && !listed_file) {
            f = so_task_fns[i].file;
            fl = mlen(f);
            mach_print("JOURNAL kernel=%s condense: %s is in %s\n", mach_kname(MACH_SELF), so_task_fns[i].fn, f);
        }
    }
    while (tl && (t[tl - 1] == ' ' || t[tl - 1] == '`' || t[tl - 1] == '\r')) tl--;
    while (ml && (m[ml - 1] == ' ' || m[ml - 1] == '`')) ml--;
    /* the measurement and the text of a timed function the model left out
       or left as the prompt's placeholder come from the summary itself */
    char mbuf[40], tbuf[96];
    for (unsigned i = 0; nl && i < obs_nphase; i++) {
        size_t pl = mlen(obs_phase[i].phase);
        if (pl != nl || !mach_same(obs_phase[i].phase, fn, nl)) continue;
        int mbad = !ml, tbad = !tl;
        for (size_t k = 0; k < ml; k++) mbad |= m[k] == '<' || m[k] == '>';
        for (size_t k = 0; k < tl; k++) tbad |= t[k] == '<' || t[k] == '>';
        if (mbad) {
            char *x = mcat(mbuf, mbuf + sizeof mbuf, obs_phase[i].request);
            x = mcat(x, mbuf + sizeof mbuf, " ms");
            m = mbuf;
            ml = (size_t)(x - mbuf);
        }
        if (tbad) {
            char *x = mcat(tbuf, tbuf + sizeof tbuf, "make it faster: it takes most of the time of ");
            x = mcat(x, tbuf + sizeof tbuf, obs_phase[i].request);
            t = tbuf;
            tl = (size_t)(x - tbuf);
        }
        if (mbad || tbad)
            mach_print("JOURNAL kernel=%s condense: %s for %s from the summary\n", mach_kname(MACH_SELF),
                       mbad && tbad ? "measure and text" : mbad ? "measure" : "text", obs_phase[i].phase);
    }
    if (!fl || !nl || !tl) { mach_print("JOURNAL kernel=%s condense line without file, fn or text\n", mach_kname(MACH_SELF)); return; }
    if (tl > 90) tl = 90;
    if (ml > 24) ml = 24;
    if (fl > 40 || nl > 40) return;
    /* the patch: "model kind=K file=F fn=N n=3 text=T measure=M", quotes
       and backslashes of the model's text left out */
    char patch[200], *d = patch, *e = patch + sizeof patch;
    d = mcat(d, e, "model kind=");
    d = mcat(d, e, fl > 5 && mach_same(f + fl - 5, ".lisp", 5) ? "lisp" : "c");
    d = mcat(d, e, " file=");
    for (size_t i = 0; i < fl && d < e - 1; i++) *d++ = f[i];
    d = mcat(d, e, " fn=");
    for (size_t i = 0; i < nl && d < e - 1; i++) *d++ = fn[i];
    d = mcat(d, e, " n=3 text=");
    for (size_t i = 0; i < tl && d < e - 1; i++) *d++ = t[i] == '"' || t[i] == '\\' || t[i] < ' ' ? '\'' : t[i];
    if (ml) {
        d = mcat(d, e, " measure=");
        for (size_t i = 0; i < ml && d < e - 1; i++) *d++ = m[i] == '"' || m[i] == '\\' || m[i] < ' ' ? '\'' : m[i];
    }
    *d = 0;
    size_t pl = (size_t)(d - patch);
    const char *why = task_protected(patch, pl);
    if (why) {
        mach_print("JOURNAL kernel=%s condense refuses a task: %s: ", mach_kname(MACH_SELF), why);
        char shown[120];
        mach_copy(shown, patch, pl < 119 ? pl : 119);
        shown[pl < 119 ? pl : 119] = 0;
        mach_print("%s\n", shown);
        return;
    }
    char fnz[48];
    mach_zero(fnz, sizeof fnz);
    mach_copy(fnz, fn, nl);
    for (unsigned i = 0; i < arch.nt; i++)
        if (!arch.t[i].done && mach_same(arch.t[i].fn, fnz, nl + 1)) {
            mach_print("JOURNAL kernel=%s condense: a task for %s is still to be done\n", mach_kname(MACH_SELF), fnz);
            return;
        }
    static struct so_lineage_record r;
    mach_zero(&r, sizeof r);
    r.kind = SO_LIN_TASK;
    r.kernel = task_mask(f, fl);
    r.task_class = SO_TASK_CLASS_CONDENSED;
    char *q = (char *)r.reason, *qe = (char *)r.reason + sizeof r.reason;
    q = mcat(q, qe, "{\"patch\": \"");
    q = mcat(q, qe, patch);
    q = mcat(q, qe, "\", \"class\": 2, \"limit\": 14400, \"probation\": 20}");
    r.reason_length = (uint32_t)(q - (char *)r.reason);
    char *tr = (char *)r.trust, *te = (char *)r.trust + sizeof r.trust;
    tr = mcat(tr, te, "condensed by ");
    tr = mcat(tr, te, mach_kname(MACH_SELF));
    tr = mcat(tr, te, " model=");
    tr = mcat(tr, te, so_model_pins[MACH_SELF].id);
    tr = mcat(tr, te, " journal_to=");
    tr = mcat_u(tr, te, obs.seq);
    r.trust_length = (uint32_t)(tr - (char *)r.trust);
    if (!r.kernel || r.reason_length >= sizeof r.reason - 1) return;
    uint32_t index;
    uint8_t hash[32];
    obs_writing = 1;
    int32_t rc = owner_append(&r, MACH_SELF, 0, &index, hash);
    obs_writing = 0;
    mach_print("JOURNAL kernel=%s condensed task index=%u rc=%d: %s\n", mach_kname(MACH_SELF), index, rc, patch);
}

static void condense_end(const char *why)
{
    struct so_ptable *t = (struct so_ptable *)(uintptr_t)mach_ptable();
    model_stop(why);
    struct so_region *r = model_region(t);
    if (r && r->writer == MACH_SELF) model_give(t, SO_KERNEL_NONE);
    ms.condense = 0;
}

/* the leader's condensing, a step at a time from mach_poll */
static int condense_step(void)
{
    struct so_ptable *t = (struct so_ptable *)(uintptr_t)mach_ptable();
    if (!model_on() || !obs.open) return 0;
    struct so_region *slot = model_region(t);
    switch (ms.condense) {
    case 0: {
        int due = obs.condense_wanted || obs_clock() - obs.condensed_ms >= (uint64_t)SO_CONDENSE_PERIOD_S * 1000ull;
        if (!due || ms.l || owner.head.sum_open || !slot || slot->writer != SO_KERNEL_NONE) return 0;
        obs.condense_wanted = 0;
        obs.condensed_ms = obs_clock();
        char *d = ms.user, *e = ms.user + 4 * 4096;
        uint32_t n = obs_summary(d, e);
        if (!n) {
            mach_print("JOURNAL kernel=%s condense: no request in the journal\n", mach_kname(MACH_SELF));
            return 1;
        }
        d += n;
        d = mcat(d, e, "Write one line for each of the slowest functions, in this form:\n"
                       "TASK file=kernels/time/lib.c fn=<function> measure=<request> ms text=<how to make it faster>");
        d = ms.system;
        e = ms.system + 4 * 4096;
        d = mcat(d, e, so_character[MACH_SELF]);
        d = mcat(d, e, "\n\n");
        d = mcat(d, e, so_condense_rules);
        mach_print("JOURNAL kernel=%s condense begins entries_to=%u\n", mach_kname(MACH_SELF), obs.seq);
        model_give(t, MACH_SELF);
        ms.condense = 1;
        return 1;
    }
    case 1:
        if (!slot || slot->writer != MACH_SELF) { condense_end("a round took the slot"); obs.condense_wanted = 1; return 1; }
        model_follow(1);
        if (model_ready() < 0) { condense_end("the model did not load"); return 1; }
        if (ms.loaded != 1) return 0;
        {
            struct model_job *j = MACH_MODEL_JOB;
            j->system = ms.system;
            j->user = ms.user;
            j->out = ms.out;
            j->cap = MODEL_OUT;
            j->max_tokens = 160;
            j->stop_block = 0;
            j->temp_milli = 0; /* greedy: the condensed tasks stay reproducible */
        }
        model_post(MODEL_OP_CHAT);
        ms.condense = 2;
        return 1;
    case 2: {
        if (!slot || slot->writer != MACH_SELF) { condense_end("a round took the slot"); obs.condense_wanted = 1; return 1; }
        if (!model_done()) return 0;
        struct model_job *j = MACH_MODEL_JOB;
        int32_t n = j->result;
        j->state = MODEL_IDLE;
        model_log();
        if (n < 0) n = 0;
        ms.out[n] = 0;
        mach_print("MODEL kernel=%s condense tokens_in=%lu tokens_out=%lu ms=%lu\n", mach_kname(MACH_SELF),
                   (unsigned long)j->tokens_in, (unsigned long)j->tokens_out, (unsigned long)(j->gen_ns / 1000000));
        {   /* the answer, as one console line */
            char shown[400];
            uint32_t k = 0;
            for (int32_t i = 0; i < n && k < sizeof shown - 1; i++) shown[k++] = ms.out[i] == '\n' ? '|' : ms.out[i];
            shown[k] = 0;
            mach_print("JOURNAL kernel=%s condense answer: %s\n", mach_kname(MACH_SELF), shown);
        }
        for (int32_t a = 0; a < n;) {
            int32_t b = a;
            while (b < n && ms.out[b] != '\n') b++;
            condense_line(ms.out + a, (size_t)(b - a));
            a = b + 1;
        }
        condense_end("the journal is condensed");
        return 1;
    }
    }
    return 0;
}
#endif
