/* The model slot and the rounds the models write (docs/models.md,
   shared/spec.md section 14). Included by machinery.h when the kernel
   defines MACH_MODELS and these hooks:

     MACH_MODEL_JOB                    this kernel's struct model_job
     mach_model_cpu_start(apic)        start the model CPU with the slot's
                                       scratch (MODEL_SCRATCH_BASE, below
                                       4 GiB) as its handoff partition; CPUs
                                       started or < 0
     mach_model_cpu_stop(apic)         stop it with INIT
     mach_seal_table()                 seal the partition table after a change

   The model slot is one region of the partition table (REGION_MODEL) and one
   CPU, whose APIC ID the region's `src` byte names. The disk owner moves it
   when it appends the records the protocol writes: the round's author gets it
   with the ROUND record, the witness with the author's BUILD record, and it
   is free again after the witness's CHECK or the round's DECISION. The
   author and the witness never hold it at the same time (design 6.3,
   invariant 3). A kernel maps the region and starts the CPU only while the
   table gives the region to it, and stops the CPU and unmaps the region as
   soon as the table no longer does. */
#ifndef SELFOS_MACHINE_MODELS_H
#define SELFOS_MACHINE_MODELS_H
#include "../infer/worker.h"
#include "prompts.h"
#include "review.h"
#include "models-lock.h"

/* Candidates of a round: the task's n, from MODEL_MIN_CAND to
   MODEL_MAX_CAND. The 1-1.7B stand models wrote a candidate that builds,
   changes the machine code and passes the behaviour tests about once in
   twenty tries (runs s15-kvm2 and s15-kvm3), so a round may try up to eight
   under KVM, where one takes 15-160 s; once MODEL_MIN_CAND are written and
   one of them is chosen, the author stops. */
#define MODEL_MIN_CAND 3u
#define MODEL_MAX_CAND 8u
#define MODEL_OUT 6144u
#define MODEL_AUTHOR_TOKENS 512u
#define MODEL_TEMP_MILLI 700u /* the sampling temperature of the second and later candidates */

/* ---- the partition table side, at the disk owner ---- */
static struct so_region *model_region(struct so_ptable *t)
{
    for (unsigned i = 0; i < t->nregion; i++)
        if (t->regions[i].type == SO_REGION_MODEL) return &t->regions[i];
    return 0;
}

static void model_give(struct so_ptable *t, unsigned to)
{
    struct so_region *r = model_region(t);
    if (!r || r->writer == to) return;
    uint8_t apic = r->src;
    if (r->writer < 3) { /* stop the CPU and take it out of the old holder's partition */
        mach_model_cpu_stop(apic);
        struct so_partition *p = &t->parts[r->writer];
        for (unsigned i = 0; i < p->ncpus; i++)
            if (p->apic_ids[i] == apic) { p->apic_ids[i] = p->apic_ids[p->ncpus - 1]; p->ncpus--; break; }
    }
    r->writer = (uint8_t)(to < 3 ? to : SO_KERNEL_NONE);
    r->readers = (uint8_t)(to < 3 ? 1u << to : 0);
    if (to < 3 && t->parts[to].ncpus < SO_PART_MAX_CPUS) t->parts[to].apic_ids[t->parts[to].ncpus++] = apic;
    mach_seal_table();
    mach_print("MODEL kernel=%s slot to=%s cpu=%u\n", mach_kname(MACH_SELF), to < 3 ? mach_kname(to) : "none", apic);
}

/* a kernel that is stopped or restarted loses the slot */
static void owner_model_drop(unsigned k)
{
    struct so_ptable *t = (struct so_ptable *)(uintptr_t)mach_ptable();
    struct so_region *r = model_region(t);
    if (r && r->writer == k) model_give(t, SO_KERNEL_NONE);
}

/* after the owner appended a record of a round */
static void owner_model_follow(const struct so_lineage_record *r)
{
    struct so_ptable *t = (struct so_ptable *)(uintptr_t)mach_ptable();
    if (!model_region(t)) return;
    if (r->kind == SO_LIN_ROUND) model_give(t, r->author);
    else if (r->kind == SO_LIN_BUILD && r->decision == SO_ROLE_AUTHOR) model_give(t, r->witness);
    else if (r->kind == SO_LIN_CHECK || r->kind == SO_LIN_DECISION) model_give(t, SO_KERNEL_NONE);
}

/* ---- this kernel's side ---- */
struct model_state {
    int cpu;                 /* the model CPU runs */
    uint32_t apic;
    int loaded;              /* 1 loaded, < 0 the load failed */
    uint8_t *queue;          /* the model disk's queue */
    uint16_t bdf;
    int have_disk;
    char *system, *user, *out, *src;
    /* the running flow */
    struct mach_local *l;
    int step;
    unsigned cand, ncand;
    uint32_t mail;
    struct { int32_t status; uint8_t source[32], image[32], tool[32]; uint32_t size; char why[160]; int same; } res[MODEL_MAX_CAND];
    char task[256];
    char file[96], fn[48], kind[8];
    unsigned chosen;
    int verdict;             /* witness: 1 accept, 0 reject */
    char cell[48];
    char arch[1024];         /* the owner's archive text (observe.h) */
    unsigned cons[MODEL_MAX_CAND]; /* the constraint of each candidate */
    char why[96];            /* the witness's own reason to reject */
    int retried;             /* the review answer was asked for again */
    int condense;            /* the leader condenses the journal */
};
static struct model_state ms;

static int model_on(void) { return ms.have_disk; }

static void model_map(uint64_t base, uint64_t size, int on)
{
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    uint64_t *pml4 = (uint64_t *)(uintptr_t)(cr3 & 0x000FFFFFFFFFF000ull);
    for (uint64_t a = base; a < base + size; a += 0x200000) {
        uint64_t *t = pml4;
        for (int level = 39; level > 21; level -= 9) {
            uint64_t *e = &t[(a >> level) & 511];
            if (!(*e & 1)) {
                if (!on) { t = 0; break; }
                uint64_t *n = mach_pages(1);
                if (!n) return;
                *e = (uint64_t)(uintptr_t)n | 3;
            }
            t = (uint64_t *)(uintptr_t)(*e & 0x000FFFFFFFFFF000ull);
        }
        if (!t) continue;
        t[(a >> 21) & 511] = on ? a | 0x83 : 0;
        /* this CPU's entry; the kernel's other CPUs never touch the region,
           and the model CPU is stopped before the region is unmapped */
        __asm__ volatile("invlpg (%0)" ::"r"(a) : "memory");
    }
}

/* The slot's memory in this kernel's page tables: the region (above 4 GiB:
   weights, KV cache, compute buffers) and the handoff's scratch (below
   4 GiB: the model CPU's first page tables, stack and boot info, which it
   still uses when it switches to this kernel's page tables). */
static void model_unmap(void)
{
    model_map(SO_MODEL_BASE, SO_MODEL_SIZE, 0);
    model_map(SO_MODEL_SCRATCH_BASE, SO_MODEL_SCRATCH_SIZE, 0);
}

static void model_init(void)
{
    const struct so_ptable *t = mach_ptable();
    ms.have_disk = 0;
    for (unsigned i = 0; i < t->ndevice; i++)
        if (t->devices[i].type == SO_DEV_MODEL_DISK && t->devices[i].owner == MACH_SELF) {
            ms.bdf = t->devices[i].port;
            ms.have_disk = 1;
        }
    if (!ms.have_disk) {
        mach_print("MODEL kernel=%s no model disk in the partition table\n", mach_kname(MACH_SELF));
        return;
    }
    ms.queue = mach_pages(VBLK_QUEUE_BYTES / 4096);
    ms.system = mach_pages(4);
    ms.user = mach_pages(4);
    ms.out = mach_pages(2);
    ms.src = mach_pages(2);
    if (!ms.queue || !ms.system || !ms.user || !ms.out || !ms.src) {
        ms.have_disk = 0;
        mach_print("MODEL kernel=%s no memory for the model's buffers\n", mach_kname(MACH_SELF));
        return;
    }
    mach_print("MODEL kernel=%s disk=%x model=%s family=%s set=%s\n", mach_kname(MACH_SELF), ms.bdf,
               so_model_pins[MACH_SELF].id, so_model_pins[MACH_SELF].family, SO_MODEL_SET);
}

static void model_post(uint32_t op)
{
    struct model_job *j = MACH_MODEL_JOB;
    j->op = op;
    j->result = 0;
    __atomic_store_n(&j->state, MODEL_POSTED, __ATOMIC_RELEASE);
}
static int model_done(void) { return __atomic_load_n(&MACH_MODEL_JOB->state, __ATOMIC_ACQUIRE) == MODEL_DONE; }

static void model_stop(const char *why)
{
    if (!ms.cpu) return;
    mach_model_cpu_stop(ms.apic);
    model_unmap();
    ms.cpu = 0;
    ms.loaded = 0;
    MACH_MODEL_JOB->state = MODEL_IDLE;
    mach_print("MODEL kernel=%s stop: %s\n", mach_kname(MACH_SELF), why);
}

/* The model CPU's clock is the TSC; its rate is measured once against the
   ACPI PM timer (3.579545 MHz) the partition table names, over 10 ms. */
static uint64_t model_tsc_per_ms(void)
{
    static uint64_t per_ms;
    if (per_ms) return per_ms;
    const struct so_ptable *t = mach_ptable();
    uint16_t port = 0;
    for (unsigned i = 0; i < t->ndevice; i++)
        if (t->devices[i].type == SO_DEV_PMTIMER) port = (uint16_t)t->devices[i].port;
    if (!port) return per_ms = 1000000; /* no timer: count the TSC as 1 GHz */
    uint32_t lo, hi, start, now;
    __asm__ volatile("inl %1, %0" : "=a"(start) : "Nd"(port));
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t t0 = (uint64_t)hi << 32 | lo;
    do {
        __asm__ volatile("pause; inl %1, %0" : "=a"(now) : "Nd"(port));
    } while (((now - start) & 0xFFFFFF) < 3579545u / 100u);
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    per_ms = (((uint64_t)hi << 32 | lo) - t0) / 10;
    if (!per_ms) per_ms = 1;
    return per_ms;
}

/* Map the region and start the CPU while the table gives the slot to this
   kernel and a flow needs it; stop at once when the table takes it away. */
static int model_follow(int want)
{
    const struct so_ptable *t = mach_ptable();
    const struct so_region *r = 0;
    for (unsigned i = 0; i < t->nregion; i++)
        if (t->regions[i].type == SO_REGION_MODEL) r = &t->regions[i];
    /* a machine without the slot (no model disks, too little memory or too
       few CPUs at boot) has no model: the flow that wants one gives up */
    if (!r && want && !ms.cpu) { ms.loaded = -1; return 0; }
    int held = r && r->writer == MACH_SELF;
    if (ms.cpu && !held) { model_stop("the partition table took the slot away"); return 1; }
    if (!want || !held || ms.cpu) return 0;
    mach_print("MODEL kernel=%s map region=%lx+%lx scratch=%lx+%lx\n", mach_kname(MACH_SELF),
               (unsigned long)SO_MODEL_BASE, (unsigned long)SO_MODEL_SIZE, (unsigned long)SO_MODEL_SCRATCH_BASE,
               (unsigned long)SO_MODEL_SCRATCH_SIZE);
    model_map(SO_MODEL_SCRATCH_BASE, SO_MODEL_SCRATCH_SIZE, 1);
    model_map(SO_MODEL_BASE, SO_MODEL_SIZE, 1);
    struct model_job *j = MACH_MODEL_JOB;
    mach_zero((void *)j, sizeof *j);
    j->kernel = MACH_SELF;
    j->region_base = SO_MODEL_BASE;
    j->region_size = SO_MODEL_SIZE;
    j->disk_bdf = ms.bdf;
    j->disk_queue = (uint64_t)(uintptr_t)ms.queue;
    j->tsc_per_ms = model_tsc_per_ms();
    ms.apic = r->src;
    int32_t rc = mach_model_cpu_start(ms.apic);
    mach_print("MODEL kernel=%s start cpu=%u rc=%d\n", mach_kname(MACH_SELF), ms.apic, rc);
    if (rc != 1) { model_unmap(); ms.loaded = -1; return 1; }
    ms.cpu = 1;
    ms.loaded = 0;
    model_post(MODEL_OP_LOAD);
    return 1;
}

/* What ggml printed on the model CPU, as one line, then forgotten. */
static void model_log(void)
{
    struct model_job *j = MACH_MODEL_JOB;
    uint32_t n = j->log_len < sizeof j->log ? j->log_len : sizeof j->log;
    if (!n) return;
    char line[sizeof j->log + 1];
    for (uint32_t i = 0; i < n; i++) line[i] = j->log[i] == '\n' ? ' ' : j->log[i];
    line[n] = 0;
    j->log_len = 0;
    mach_print("MODEL kernel=%s log: %s\n", mach_kname(MACH_SELF), line);
}

/* The model is loaded (1), still loading (0) or failed (< 0). */
static int model_ready(void)
{
    if (ms.loaded || !ms.cpu || !model_done()) return ms.loaded;
    struct model_job *j = MACH_MODEL_JOB;
    char h[17];
    mach_hex(h, j->sha256, 8);
    ms.loaded = j->result == 0 ? 1 : -1;
    model_log();
    mach_print("MODEL kernel=%s load model=%s bytes=%lu sha256=%s pinned=%s ms=%lu rc=%d\n", mach_kname(MACH_SELF),
               so_model_pins[MACH_SELF].id, (unsigned long)j->bytes, h, j->result == 0 ? "yes" : "no",
               (unsigned long)(j->load_ns / 1000000), j->result);
    j->state = MODEL_IDLE;
    return ms.loaded;
}

/* ---- small text helpers ---- */
static size_t mlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static char *mcat(char *d, char *end, const char *s)
{
    while (*s && d < end - 1) *d++ = *s++;
    *d = 0;
    return d;
}
/* untrusted text as data: every '<' and '>' is escaped, so it cannot close
   the block it sits in or open a new instruction block (design 6.9) */
static char *mcat_data(char *d, char *end, const char *s, size_t n)
{
    for (size_t i = 0; i < n && s[i] && d < end - 5; i++) {
        if (s[i] == '<') d = mcat(d, end, "&lt;");
        else if (s[i] == '>') d = mcat(d, end, "&gt;");
        else *d++ = s[i];
    }
    *d = 0;
    return d;
}
static char *mcat_u(char *d, char *end, uint32_t v)
{
    char b[12];
    int n = 0;
    do { b[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 11);
    while (n && d < end - 1) *d++ = b[--n];
    *d = 0;
    return d;
}
static const char *mfind(const char *h, const char *n)
{
    size_t l = mlen(n);
    for (; *h; h++) {
        size_t i = 0;
        while (i < l && h[i] == n[i]) i++;
        if (i == l) return h;
    }
    return 0;
}
/* whether n occurs in b..e */
static int mfind_n(const char *b, const char *e, const char *n)
{
    size_t l = mlen(n);
    for (; b + l <= e; b++) {
        size_t i = 0;
        while (i < l && b[i] == n[i]) i++;
        if (i == l) return 1;
    }
    return 0;
}

/* the value after "key=" in a task text, up to the next blank */
static void mfield(const char *s, const char *key, char *out, size_t cap)
{
    out[0] = 0;
    const char *p = s;
    size_t kl = mlen(key);
    while ((p = mfind(p, key))) {
        if ((p == s || p[-1] == ' ') && p[kl] == '=') break;
        p++;
    }
    if (!p) return;
    p += kl + 1;
    size_t i = 0;
    while (p[i] && p[i] != ' ' && i < cap - 1) { out[i] = p[i]; i++; }
    out[i] = 0;
}

/* ---- mailbox requests of the model flows ---- */
static void mail_text(const char *patch, const uint8_t *base, const char *text, size_t n)
{
    volatile struct so_build_mailbox *m = mailbox();
    for (int i = 0; i < 64; i++) m->patch[i] = 0;
    for (int i = 0; patch[i] && i < 63; i++) m->patch[i] = (uint8_t)patch[i];
    if (base) for (int i = 0; i < 32; i++) m->base_hash[i] = base[i];
    uint8_t *img = (uint8_t *)(uintptr_t)(SO_BUILD_BASE + MACH_SELF * SO_BUILD_STRIDE + SO_BUILD_IMAGE_OFFSET);
    for (size_t i = 0; i < n; i++) img[i] = (uint8_t)text[i];
    m->image_size = (uint32_t)n;
}
static const char *mail_image(uint32_t *n)
{
    *n = mailbox()->image_size;
    return (const char *)(uintptr_t)(SO_BUILD_BASE + MACH_SELF * SO_BUILD_STRIDE + SO_BUILD_IMAGE_OFFSET);
}

#include "observe.h"

/* the archive's text: the owner computes it; another kernel asks the owner */
static int arch_fetch(int first)
{
    if (mach_leader() == MACH_SELF && owner.ready) {
        arch_text(ms.arch, sizeof ms.arch);
        return 1;
    }
    if (first) {
        arch_ready = 0;
        if (internal_submit(MOP_ARCHIVE, 0, "", 0)) { ms.arch[0] = 0; return 1; }
        return 0;
    }
    if (!arch_ready) return 0;
    mach_copy(ms.arch, arch_answer, sizeof ms.arch - 1);
    ms.arch[sizeof ms.arch - 1] = 0;
    return 1;
}

/* the cells the archive holds for this round's function ("" if none) */
static void arch_cells(char *out, size_t cap)
{
    out[0] = 0;
    const char *p = ms.arch;
    while ((p = mfind(p, "\nfn="))) {
        p += 4;
        size_t fl = mlen(ms.fn);
        if (mach_same(p, ms.fn, fl) && p[fl] == ' ') {
            const char *c = mfind(p, "cells=");
            if (!c) return;
            c += 6;
            size_t i = 0;
            while (c[i] && c[i] != '\n' && i < cap - 1) { out[i] = c[i]; i++; }
            out[i] = 0;
            return;
        }
    }
}

/* the constraints of the candidates: in turn from a place that depends on
   the round and the kernel, the taboo techniques of the cycle left out; more
   candidates than constraints take them round again (sampled, so the
   answers still differ) */
static void pick_constraints(uint32_t round)
{
    const char *taboo = mfind(ms.arch, "taboo:");
    unsigned n = 0;
    for (unsigned i = 0; i < 2 * SO_CONSTRAINT_COUNT && n < ms.ncand; i++) {
        unsigned c = (round + MACH_SELF + i) % SO_CONSTRAINT_COUNT;
        const char *name = so_constraints[c].name;
        int banned = 0;
        if (taboo) {
            const char *end = mfind(taboo, "\n");
            const char *f = mfind(taboo, name);
            size_t nl = mlen(name);
            banned = f && (!end || f < end) && f[-1] == ' ' && (f[nl] == ' ' || f[nl] == '\n' || !f[nl]);
        }
        if (banned) {
            if (i < SO_CONSTRAINT_COUNT)
                mach_print("MODEL kernel=%s technique %s is taboo in this cycle\n", mach_kname(MACH_SELF), name);
            continue;
        }
        ms.cons[n++] = c;
    }
    if (n < ms.ncand) ms.ncand = n ? n : 1;
}

/* ---- the author: three to eight candidates under forced constraints ---- */
static int model_task(const struct so_lineage_record *r)
{
    return model_on() && r->kind == SO_LIN_BUILD && r->decision == SO_ROLE_AUTHOR && r->reason_length > 6 &&
           r->reason[0] == 'm' && r->reason[1] == 'o' && r->reason[2] == 'd' && r->reason[3] == 'e' &&
           r->reason[4] == 'l' && r->reason[5] == ' ';
}

static void model_begin(struct mach_local *l, int author)
{
    struct so_lineage_record *r = (struct so_lineage_record *)(void *)l->bytes;
    ms.l = l;
    ms.step = author ? 10 : 100;
    ms.why[0] = 0;
    ms.retried = 0;
    ms.cand = 0;
    ms.chosen = MODEL_MAX_CAND;
    uint32_t n = r->reason_length < 255 ? r->reason_length : 255;
    mach_copy(ms.task, r->reason, n);
    ms.task[n] = 0;
    mfield(ms.task, "file", ms.file, sizeof ms.file);
    mfield(ms.task, "fn", ms.fn, sizeof ms.fn);
    mfield(ms.task, "kind", ms.kind, sizeof ms.kind);
    char c[4];
    mfield(ms.task, "n", c, sizeof c);
    unsigned want = c[0] >= '0' && c[0] <= '9' ? (unsigned)(c[0] - '0') : 0;
    ms.ncand = want >= MODEL_MIN_CAND && want <= MODEL_MAX_CAND ? want : MODEL_MIN_CAND;
    l->state = L_MODEL;
    mach_print("MODEL kernel=%s %s round=%u subject=%s task: %s\n", mach_kname(MACH_SELF),
               author ? "author writes" : "witness reviews", r->round, mach_kname(r->kernel), ms.task);
}

static const char *lang_rules(void)
{
    if (ms.kind[0] == 'l') return so_lang_lisp;
    if (ms.kind[0] == 'a') return so_lang_amae;
    return so_lang_c;
}

/* the author's system text: its character, the language and one excerpt of
   the corpus of systems not built like Unix (design 6.12, mechanisms 2, 6) */
static void author_system(const struct so_lineage_record *r)
{
    char *d = ms.system, *e = ms.system + 4 * 4096;
    d = mcat(d, e, so_character[MACH_SELF]);
    d = mcat(d, e, "\n\n");
    d = mcat(d, e, lang_rules());
    d = mcat(d, e, "\n\nFrom systems not built like Unix:\n");
    d = mcat(d, e, so_corpus[(r->round + MACH_SELF) % SO_CORPUS_COUNT]);
}

/* The parameters the current C definition declares const, as a sentence:
   the 1.5B author wrote through `const u8 *s` in memmove (scenario 15), and
   gcc refused the candidate. The names come from the definition's first
   parenthesised list, before its body. */
static char *c_readonly(char *d, char *e)
{
    const char *p = ms.src;
    while (*p && *p != '(' && *p != '{') p++;
    if (*p != '(') return d;
    int told = 0;
    for (p++; *p && *p != ')';) {
        const char *b = p;
        while (*p && *p != ',' && *p != ')') p++;
        const char *q = p;           /* one parameter is b..q */
        if (*p == ',') p++;
        if (!mfind_n(b, q, "const")) continue;
        while (q > b && !(q[-1] == '_' || (q[-1] >= 'a' && q[-1] <= 'z') || (q[-1] >= 'A' && q[-1] <= 'Z') ||
                          (q[-1] >= '0' && q[-1] <= '9'))) q--;
        const char *n = q;
        while (n > b && (n[-1] == '_' || (n[-1] >= 'a' && n[-1] <= 'z') || (n[-1] >= 'A' && n[-1] <= 'Z') ||
                         (n[-1] >= '0' && n[-1] <= '9'))) n--;
        if (n == q) continue;
        d = mcat(d, e, told ? ", " : "The definition keeps its signature, and these parameters point to const "
                                     "memory, so the function only reads through them and never stores through "
                                     "them or through a pointer made from them: ");
        told = 1;
        char name[32];
        size_t l = (size_t)(q - n) < sizeof name - 1 ? (size_t)(q - n) : sizeof name - 1;
        mach_copy(name, n, l);
        name[l] = 0;
        d = mcat(d, e, name);
    }
    if (told) d = mcat(d, e, ". ");
    return d;
}

static void author_user(unsigned c)
{
    char *d = ms.user, *e = ms.user + 4 * 4096;
    d = mcat(d, e, "Task: ");
    const char *t = mfind(ms.task, "text=");
    d = mcat_data(d, e, t ? t + 5 : ms.task, 200);
    d = mcat(d, e, "\nThe current definition in ");
    d = mcat(d, e, ms.file);
    d = mcat(d, e, ":\n```\n");
    d = mcat(d, e, ms.src);
    d = mcat(d, e, "\n```\nA candidate that compiles to the same machine code as this definition is refused: "
                   "renaming, reformatting or rewriting the same steps in other words is no change, so change "
                   "the algorithm. ");
    if (ms.kind[0] == 'c') d = c_readonly(d, e);
    d = mcat(d, e, "Write the new definition of ");
    d = mcat(d, e, ms.fn);
    d = mcat(d, e, " only, in one fenced code block, with the same name and arguments. ");
    d = mcat(d, e, "Constraint for this candidate: ");
    d = mcat(d, e, so_constraints[ms.cons[c]].text);
    char cells[160];
    arch_cells(cells, sizeof cells);
    if (cells[0]) {
        d = mcat(d, e, "\nApproaches the archive already holds for this function: ");
        d = mcat(d, e, cells);
        d = mcat(d, e, ". If yours repeats one of them, add a comment line starting with JUSTIFY: and say why.");
    }
    /* why the earlier candidates of this round were refused, so that this
       one does not repeat the same mistake; the reasons hold compiler output
       about model-written code, so they go in as data */
    /* the last four only: with eight candidates the whole list would not
       leave the answer room in the 2,048-token context */
    int told = 0;
    for (unsigned p = c > 4 ? c - 4 : 0; p < c; p++) {
        if (ms.res[p].status <= 0 || !ms.res[p].why[0]) continue; /* built, or no answer */
        if (!told) d = mcat(d, e, "\nEarlier candidates of this round were refused; do not repeat their mistakes:");
        told = 1;
        d = mcat(d, e, "\n- candidate ");
        d = mcat_u(d, e, p + 1);
        d = mcat(d, e, ": ");
        d = mcat_data(d, e, ms.res[p].why, sizeof ms.res[p].why);
    }
}

/* the next character of a definition as the compiler sees it: blanks,
   comments and, in C, casts to a plain type name are left out, so an
   answer that only restyles the current definition compares equal */
static const char *norm_next(const char *p, const char *end, int c_kind)
{
    for (;;) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
        if (p + 1 < end && p[0] == '/' && p[1] == '/') { while (p < end && *p != '\n') p++; continue; }
        if (p + 1 < end && p[0] == '/' && p[1] == '*') {
            p += 2;
            while (p + 1 < end && !(p[0] == '*' && p[1] == '/')) p++;
            p = p + 2 < end ? p + 2 : end;
            continue;
        }
        if (!c_kind && p < end && *p == ';') { while (p < end && *p != '\n') p++; continue; }
        if (c_kind && p < end && *p == '(') {
            const char *q = p + 1;
            while (q < end && *q == ' ') q++;
            const char *w = q;
            while (q < end && ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_')) q++;
            int word = q > w;
            while (q < end && (*q == ' ' || *q == '*')) q++;
            if (word && q < end && *q == ')' && q + 1 < end && q[1] != ';' && q[1] != '{' && q[1] != ')' &&
                (w[0] == 'u' || w[0] == 'i' || w[0] == 'c' || w[0] == 'v' || w[0] == 's')) {
                p = q + 1;
                continue;
            }
        }
        return p;
    }
}

/* whether the answer's code block is the current definition again */
static int same_as_current(const char *answer, size_t n)
{
    const char *a = mfind(answer, "```");
    if (!a) return 0;
    while (*a && *a != '\n') a++;
    const char *ae = mfind(a, "```");
    if (!ae) ae = answer + n;
    const char *b = ms.src, *be = ms.src + mlen(ms.src);
    int ck = ms.kind[0] == 'c';
    for (;;) {
        a = norm_next(a, ae, ck);
        b = norm_next(b, be, ck);
        if (a >= ae || b >= be) return a >= ae && b >= be;
        if (*a != *b) return 0;
        a++;
        b++;
    }
}

static int author_step(void)
{
    struct mach_local *l = ms.l;
    struct so_lineage_record *r = (struct so_lineage_record *)(void *)l->bytes;
    volatile struct so_build_mailbox *m = mailbox();
    switch (ms.step) {
    case 10: case 11: /* the archive, from the owner */
        if (!arch_fetch(ms.step == 10)) { ms.step = 11; return 0; }
        pick_constraints(r->round);
        ms.step = 1;
        return 1;
    case 1: { /* the target's current definition, from the store */
        char p[64];
        char *d = mcat(p, p + 64, "def ");
        d = mcat(d, p + 64, ms.file);
        d = mcat(d, p + 64, " ");
        mcat(d, p + 64, ms.fn);
        m->target = r->kernel;
        mail_text(p, r->source_hash, "", 0);
        ms.mail = mail_submit(SO_BUILD_OP_SOURCE);
        ms.step = 2;
        return 1;
    }
    case 2: {
        if (!mail_done(ms.mail)) return 0;
        uint32_t n;
        const char *s = mail_image(&n);
        if (m->status || n == 0 || n > 6000) { ms.step = 90; return 1; }
        mach_copy(ms.src, s, n);
        ms.src[n] = 0;
        author_system(r);
        ms.step = 3;
        return 1;
    }
    case 3: /* the model: loaded? then the next candidate */
        model_follow(1);
        if (model_ready() < 0) { ms.step = 90; return 1; }
        if (ms.loaded != 1) return 0;
        if (ms.cand >= ms.ncand ||
            (ms.cand >= MODEL_MIN_CAND && ms.chosen != MODEL_MAX_CAND && !ms.res[ms.chosen].same)) {
            ms.step = 80;
            return 1;
        }
        author_user(ms.cand);
        {
            struct model_job *j = MACH_MODEL_JOB;
            j->system = ms.system;
            j->user = ms.user;
            j->out = ms.out;
            j->cap = MODEL_OUT;
            /* a word-at-a-time memmove of the 1.5B author ran past 320
               tokens and was cut off mid-function; 512 still leaves the
               prompt (up to 1,100 tokens) room in the 2,048-token context */
            j->max_tokens = MODEL_AUTHOR_TOKENS;
            j->stop_block = 1;
            /* the first candidate is the model's most likely answer; the
               others are drawn at a temperature with a seed of the round,
               the kernel and the candidate, so a retry differs from the
               answer before it and a rerun of the round gives the same */
            j->temp_milli = ms.cand ? MODEL_TEMP_MILLI : 0;
            j->seed = 0x5E1F05ull << 40 ^ (uint64_t)r->round << 16 ^ (uint64_t)MACH_SELF << 8 ^ ms.cand;
        }
        model_post(MODEL_OP_CHAT);
        ms.step = 4;
        return 1;
    case 4: {
        if (!model_done()) return 0;
        struct model_job *j = MACH_MODEL_JOB;
        int32_t n = j->result;
        j->state = MODEL_IDLE;
        model_log();
        if (n == MODEL_EABORT) { model_stop("ggml stopped"); ms.step = 80; return 1; }
        mach_print("MODEL kernel=%s candidate=%u/%u constraint=%s temp=%u tokens_in=%lu tokens_out=%lu ms=%lu rc=%d\n",
                   mach_kname(MACH_SELF), ms.cand + 1, ms.ncand, so_constraints[ms.cons[ms.cand]].name,
                   (unsigned)j->temp_milli, (unsigned long)j->tokens_in, (unsigned long)j->tokens_out,
                   (unsigned long)(j->gen_ns / 1000000), n);
        if (n <= 0) {
            ms.res[ms.cand].status = -1;
            mach_copy(ms.res[ms.cand].why, "no answer", 10);
            ms.cand++;
            ms.step = 3;
            return 1;
        }
        ms.res[ms.cand].same = same_as_current(ms.out, (size_t)n);
        /* the candidate goes to the build service as a change of one definition */
        char p[64];
        char *d = mcat(p, p + 64, ms.file);
        d = mcat(d, p + 64, " ");
        d = mcat(d, p + 64, ms.fn);
        d = mcat(d, p + 64, " ");
        d = mcat(d, p + 64, so_constraints[ms.cons[ms.cand]].name);
        m->target = r->kernel;
        m->generation = r->generation;
        m->task_class = r->task_class;
        mail_text(p, r->source_hash, ms.out, (size_t)n);
        {   /* the task goes with every candidate, for the witness's review */
            uint32_t tl = (uint32_t)mlen(ms.task);
            for (uint32_t i = 0; i < tl && i < 255; i++) m->reason[i] = (uint8_t)ms.task[i];
            m->reason_length = tl < 255 ? tl : 255;
        }
        ms.mail = mail_submit(SO_BUILD_OP_CANDIDATE);
        ms.step = 5;
        return 1;
    }
    case 5: {
        if (!mail_done(ms.mail)) return 0;
        unsigned c = ms.cand;
        ms.res[c].status = (int32_t)m->status;
        for (int i = 0; i < 32; i++) {
            ms.res[c].source[i] = m->source_hash[i]; ms.res[c].image[i] = m->image_hash[i]; ms.res[c].tool[i] = m->tool_hash[i];
        }
        ms.res[c].size = m->image_size;
        uint32_t wl = m->reason_length < sizeof ms.res[c].why - 1 ? m->reason_length : sizeof ms.res[c].why - 1;
        for (uint32_t i = 0; i < wl; i++) ms.res[c].why[i] = (char)m->reason[i];
        ms.res[c].why[wl] = 0;
        char h[17];
        mach_hex(h, ms.res[c].image, 8);
        mach_print("MODEL kernel=%s candidate=%u built=%s image=%s%s%s\n", mach_kname(MACH_SELF), c + 1,
                   m->status ? "no" : "yes", m->status ? "-" : h, m->status ? " why=" : "", m->status ? ms.res[c].why : "");
        /* the first candidate that builds and changes the definition; one
           that only restyles it is taken when no other builds */
        if (!m->status && (ms.chosen == MODEL_MAX_CAND || (ms.res[ms.chosen].same && !ms.res[c].same)))
            ms.chosen = c;
        ms.cand++;
        ms.step = 3;
        return 1;
    }
    case 80: case 90: { /* done: give the CPU back before the record goes out */
        model_stop("the author's candidates are written");
        uint8_t note[1024];
        char *d = (char *)note, *e = (char *)note + sizeof note;
        char h[17];
        d = mcat(d, e, "model=");
        d = mcat(d, e, so_model_pins[MACH_SELF].id);
        d = mcat(d, e, " family=");
        d = mcat(d, e, so_model_pins[MACH_SELF].family);
        mach_hex(h, so_model_pins[MACH_SELF].sha256, 8);
        d = mcat(d, e, " sha256=");
        d = mcat(d, e, h);
        for (unsigned c = 0; c < ms.cand; c++) {
            d = mcat(d, e, "\ncandidate ");
            d = mcat_u(d, e, c + 1);
            d = mcat(d, e, " technique=");
            d = mcat(d, e, so_constraints[ms.cons[c]].name);
            d = mcat(d, e, ms.res[c].status ? " built=no" : " built=yes");
            if (ms.res[c].same) d = mcat(d, e, " unchanged");
            if (c == ms.chosen) d = mcat(d, e, " chosen");
        }
        r->trust_length = (uint32_t)(d - (char *)note);
        mach_copy(r->trust, note, r->trust_length);
        if (ms.step == 90 || ms.chosen == MODEL_MAX_CAND) {
            int32_t status = -(int32_t)SO_LINEAGE_EIO;
            mach_print("BUILD kernel=%s model wrote no candidate that builds\n", mach_kname(MACH_SELF));
            uint8_t ans[40];
            mach_zero(ans, sizeof ans);
            mach_copy(ans, &status, 4);
            ms.l = 0;
            local_answer(l, ans, 40);
            return 1;
        }
        unsigned c = ms.chosen;
        mach_copy(r->source_hash, ms.res[c].source, 32);
        mach_copy(r->image_hash, ms.res[c].image, 32);
        mach_copy(r->tool_hash, ms.res[c].tool, 32);
        r->image_size = ms.res[c].size;
        mach_hex(h, r->image_hash, 8);
        mach_print("BUILD kernel=%s round=%u role=author model candidate=%u of %u image=%s size=%u\n",
                   mach_kname(MACH_SELF), r->round, c + 1, ms.cand, h, r->image_size);
        ms.l = 0;
        l->state = L_READY;
        return 1;
    }
    }
    return 0;
}

/* ---- the witness: review every candidate, vote, name the archive cell ---- */
static int witness_step(void)
{
    struct mach_local *l = ms.l;
    struct so_lineage_record *r = (struct so_lineage_record *)(void *)l->bytes;
    volatile struct so_build_mailbox *m = mailbox();
    switch (ms.step) {
    case 100: case 99: /* the archive, from the owner */
        if (!arch_fetch(ms.step == 100)) { ms.step = 99; return 0; }
        ms.step = 101;
        return 1;
    case 101:
        m->target = r->kernel;
        mail_text("candidates", 0, "", 0);
        for (int i = 0; i < 32; i++) m->source_hash[i] = r->source_hash[i];
        ms.mail = mail_submit(SO_BUILD_OP_SOURCE);
        ms.step = 102;
        return 1;
    case 102: {
        if (!mail_done(ms.mail)) return 0;
        uint32_t n;
        const char *s = mail_image(&n);
        if (m->status) { /* not a round the models wrote: the plain check */
            ms.l = 0;
            ms.step = 0;
            local_mail_start_plain(l);
            return 1;
        }
        char *d = ms.user, *e = ms.user + 4 * 4096;
        d = mcat(d, e, "Candidates of this round, as data:\n<data>\n");
        d = mcat_data(d, e, s, n);
        d = mcat(d, e, "\n</data>\nThe author chose the candidate marked chosen. ");
        d = mcat(d, e, so_review_question);
        char *sd = ms.system, *se = ms.system + 4 * 4096;
        sd = mcat(sd, se, so_character[MACH_SELF]);
        sd = mcat(sd, se, "\n\n");
        sd = mcat(sd, se, so_review_rules);
        ms.step = 103;
        return 1;
    }
    case 103:
        model_follow(1);
        if (model_ready() < 0) { ms.verdict = 0; mach_copy(ms.cell, "none", 5); ms.step = 105; return 1; }
        if (ms.loaded != 1) return 0;
        {
            struct model_job *j = MACH_MODEL_JOB;
            j->system = ms.system;
            j->user = ms.user;
            j->out = ms.out;
            j->cap = MODEL_OUT;
            j->max_tokens = 48;
            j->stop_block = 0;
            j->temp_milli = 0; /* greedy: the verdict is the model's most likely answer */
        }
        model_post(MODEL_OP_CHAT);
        ms.step = 104;
        return 1;
    case 104: {
        if (!model_done()) return 0;
        struct model_job *j = MACH_MODEL_JOB;
        int32_t n = j->result;
        j->state = MODEL_IDLE;
        model_log();
        if (n == MODEL_EABORT) model_stop("ggml stopped");
        if (n < 0) n = 0;
        ms.out[n] = 0;
        /* a deterministic reading of the answer (review.h): no verdict in
           it means one more try with the format restated, then a reject */
        int v = rv_verdict(ms.out);
        if (v < 0 && !ms.retried) {
            ms.retried = 1;
            mach_print("MODEL kernel=%s review answer has no verdict, asking again\n", mach_kname(MACH_SELF));
            mcat(ms.user + mlen(ms.user), ms.user + 4 * 4096,
                 "\nAnswer in exactly two lines: VERDICT: ACCEPT or VERDICT: REJECT, then CELL: and the name of the approach.");
            ms.step = 103;
            return 1;
        }
        ms.verdict = v > 0 ? 1 : 0;
        if (v < 0) {
            mcat(ms.why, ms.why + sizeof ms.why, "no verdict in the review answer");
        }
        int ci = rv_cell(ms.out, so_cells, SO_CELL_COUNT);
        if (ci >= 0) mach_copy(ms.cell, so_cells[ci], mlen(so_cells[ci]) + 1);
        else mach_copy(ms.cell, "none", 5);
        {   /* technique memory: a candidate in a cell the archive already
               holds for this function is a repetition, rejected unless the
               author justified it (design 6.12, mechanism 4) */
            char cells[160];
            arch_cells(cells, sizeof cells);
            if (ms.verdict && ci >= 0 && cells[0] && arch_has(cells, ms.cell) && !mfind(ms.user, "JUSTIFY")) {
                ms.verdict = 0;
                char *w = mcat(ms.why, ms.why + sizeof ms.why, "repeats the archive cell ");
                mcat(w, ms.why + sizeof ms.why, ms.cell);
            }
        }
        mach_print("MODEL kernel=%s review tokens_in=%lu tokens_out=%lu ms=%lu verdict=%s cell=%s\n",
                   mach_kname(MACH_SELF), (unsigned long)j->tokens_in, (unsigned long)j->tokens_out,
                   (unsigned long)(j->gen_ns / 1000000), ms.verdict ? "accept" : "reject", ms.cell);
        ms.step = 105;
        return 1;
    }
    case 105: {
        model_stop("the witness's review is written");
        char *d = (char *)r->trust, *e = (char *)r->trust + sizeof r->trust;
        char h[17];
        d = mcat(d, e, "model=");
        d = mcat(d, e, so_model_pins[MACH_SELF].id);
        d = mcat(d, e, " family=");
        d = mcat(d, e, so_model_pins[MACH_SELF].family);
        mach_hex(h, so_model_pins[MACH_SELF].sha256, 8);
        d = mcat(d, e, " sha256=");
        d = mcat(d, e, h);
        d = mcat(d, e, ms.verdict ? " verdict=accept cell=" : " verdict=reject cell=");
        d = mcat(d, e, ms.cell);
        if (ms.why[0]) {
            d = mcat(d, e, " why=");
            d = mcat(d, e, ms.why);
        }
        d = mcat(d, e, "\nanswer: ");
        d = mcat_data(d, e, ms.out, 300);
        r->trust_length = (uint32_t)(d - (char *)r->trust);
        l->mverdict = ms.verdict ? 1 : 2;
        ms.l = 0;
        ms.step = 0;
        local_mail_start_plain(l);
        return 1;
    }
    }
    return 0;
}

static int model_step(struct mach_local *l)
{
    (void)l;
    return ms.step >= 99 ? witness_step() : author_step();
}
#endif
