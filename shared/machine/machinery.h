/* The machinery under the protocol module (shared/spec.md sections 9-11):
   the lineage disk owner, two-cell writes, boot slots, machine requests and
   the requesting side of the milestone-1 build mailbox.

   Header-only and freestanding; exactly one C file per kernel includes it
   after defining these hooks:

     MACH_SELF                         this kernel's ID
     mach_ptable()                     the partition table (const)
     mach_print(fmt, ...)              console output
     mach_pages(n)                     n zeroed, identity-mapped private pages
     mach_send(to, type, p, len)       queue a system letter; 0 queued, -1 full
     mach_stop(kernel)                 stop a partition with INIT; CPUs or < 0
     mach_start(kernel, gen, addr, size)  start an image; CPUs started or < 0
     mach_answer(id, p, len)           an answer for this kernel's own module
     mach_device_writable()            map the lineage disk registers writable
     mach_set_leader(leader, standby)  write a planned lead switch into the
                                       partition table and seal it
     mach_take_table()                 make the partition table writable for
                                       this kernel, the new leader

   The machinery decides nothing about rounds: it carries out requests and
   enforces the append rules of section 9, which make two decisions for one
   round and an accept without two unchanged kernels impossible. */
#ifndef SELFOS_MACHINERY_H
#define SELFOS_MACHINERY_H
#include <stdint.h>
#include <stddef.h>
#include "../gen/selfos.h"
#include "sha256.h"
#include "virtio-blk.h"
/* the name of kernel 2 in console lines: the Makefile's THIRD */
#ifndef SELFOS_THIRD
#define SELFOS_THIRD "relations"
#endif
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"

#define MACH_SECTOR 512u
#define MACH_REC_SECTORS (SO_LINEAGE_RECORD_SIZE / MACH_SECTOR)
#define MACH_MAX_GEN 64u
#define MACH_LOCAL 16u
#define MACH_ROUND_RECORDS 64u

enum { MOP_READ = 2, MOP_WRITE = 3, MOP_STOP = 4, MOP_START = 5 };
#ifdef MACH_MODELS
static void owner_model_follow(const struct so_lineage_record *r);
static void owner_model_drop(unsigned k);
static void arch_absorb(const struct so_lineage_record *r);
static void arch_reset(void);
static void obs_open(void);
static uint32_t obs_execute(uint32_t op, uint32_t arg, const uint8_t *bytes, uint32_t len, uint8_t *ans);
static void internal_answer(uint32_t op, const uint8_t *ans, uint32_t n);
static const char *task_rule(const struct so_lineage_record *r);
#endif

static void mach_copy(void *d, const void *s, size_t n)
{
    uint8_t *a = d;
    const uint8_t *b = s;
    for (size_t i = 0; i < n; i++) a[i] = b[i];
}
static void mach_zero(void *d, size_t n)
{
    uint8_t *a = d;
    for (size_t i = 0; i < n; i++) a[i] = 0;
}
static int mach_same(const void *x, const void *y, size_t n)
{
    const uint8_t *a = x, *b = y;
    for (size_t i = 0; i < n; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}
static uint32_t mach_crc32c(const void *p, size_t n)
{
    const uint8_t *b = p;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= b[i];
        for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0x82F63B78u : c >> 1;
    }
    return ~c;
}
static void mach_hex(char *out, const uint8_t *h, unsigned n)
{
    static const char d[] = "0123456789abcdef";
    for (unsigned i = 0; i < n; i++) { out[2 * i] = d[h[i] >> 4]; out[2 * i + 1] = d[h[i] & 15]; }
    out[2 * n] = 0;
}
static const char *mach_kname(unsigned k) { return k == 0 ? "time" : k == 1 ? "graph" : k == 2 ? SELFOS_THIRD : "?"; }

/* ---- the disk owner ---- */
struct mach_round_record {
    uint32_t kind, decision;
    uint8_t source[32], image[32];
};
struct mach_generation {
    uint32_t generation, size;
    uint8_t image[32];
};
struct mach_owner {
    int ready;
    struct vblk v;
    uint8_t *queue, *hdr, *status, *sector, *buf;
    uint32_t buf_bytes;
    uint32_t count;
    struct so_lineage_record head;
    struct mach_round_record round[MACH_ROUND_RECORDS];
    uint32_t nround;
    struct mach_generation gens[3][MACH_MAX_GEN];
    uint32_t ngen[3];
    struct so_lead_cell lead;
    struct so_slot_cell cell[3];
    unsigned lead_at, cell_at[3]; /* which sector of each pair holds the active cell */
    int reset_port, reset_value;
    uint8_t protocol[32];  /* the protocol module's hash, from its GENESIS record */
    int has_protocol;
    uint32_t handover;     /* 1 + leader + 4 * standby of a planned switch to carry out */
    int took;              /* this kernel tried to take the disk after a planned switch */
};
static struct mach_owner owner;
static int mach_available;

static int disk_io(uint32_t type, uint64_t lba, void *buf, uint32_t sectors)
{
    if (vblk_request(&owner.v, type, lba, buf, sectors, owner.hdr, owner.status)) return -1;
    if (type == 1 && vblk_request(&owner.v, 4, 0, 0, 0, owner.hdr, owner.status)) return -1;
    return 0;
}
static int disk_read(uint64_t lba, void *buf, uint32_t sectors) { return disk_io(0, lba, buf, sectors); }
static int disk_write(uint64_t lba, void *buf, uint32_t sectors) { return disk_io(1, lba, buf, sectors); }

/* The active cell of a pair: valid magic and crc, larger sequence. */
static int cell_pick(uint64_t lba, void *out, size_t size, size_t crc_off, unsigned *at)
{
    *at = 1;
    uint64_t best = 0;
    int found = 0;
    for (unsigned i = 0; i < 2; i++) {
        if (disk_read(lba + i, owner.sector, 1)) return -1;
        uint8_t c[64];
        mach_copy(c, owner.sector, size);
        uint32_t crc;
        mach_copy(&crc, c + crc_off, 4);
        mach_zero(c + crc_off, 4);
        uint64_t magic, seq;
        mach_copy(&magic, c, 8);
        mach_copy(&seq, c + 8, 8);
        if (magic != SO_CELL_MAGIC || mach_crc32c(c, size) != crc) continue;
        if (!found || seq > best) {
            best = seq;
            found = 1;
            *at = i;
            mach_copy(out, owner.sector, size);
        }
    }
    return found ? 0 : -1;
}
/* A two-cell write: the other cell gets sequence + 1 in one sector write. */
static int cell_write(uint64_t lba, void *cell, size_t size, size_t crc_off, unsigned *at)
{
    uint64_t seq;
    mach_copy(&seq, (uint8_t *)cell + 8, 8);
    seq++;
    mach_copy((uint8_t *)cell + 8, &seq, 8);
    uint64_t magic = SO_CELL_MAGIC;
    mach_copy(cell, &magic, 8);
    mach_zero((uint8_t *)cell + crc_off, 4);
    uint32_t crc = mach_crc32c(cell, size);
    mach_copy((uint8_t *)cell + crc_off, &crc, 4);
    /* the new cell goes into the other sector: the active one is never overwritten */
    mach_zero(owner.sector, MACH_SECTOR);
    mach_copy(owner.sector, cell, size);
    if (disk_write(lba + (*at ^ 1), owner.sector, 1)) return -1;
    *at ^= 1;
    return 0;
}
static int lead_cell_write(uint32_t leader, uint32_t standby)
{
    owner.lead.leader = leader;
    owner.lead.standby = standby;
    return cell_write(SO_DISK_LEAD_LBA, &owner.lead, sizeof owner.lead, offsetof(struct so_lead_cell, crc),
                      &owner.lead_at);
}
static int slot_cell_write(unsigned k)
{
    owner.cell[k].kernel = k;
    return cell_write(SO_DISK_CELL_LBA + 2 * k, &owner.cell[k], sizeof owner.cell[k],
                      offsetof(struct so_slot_cell, crc), &owner.cell_at[k]);
}

static void record_hash(struct so_lineage_record *r)
{
    sha256_buf(r, SO_LINEAGE_HASHED, r->hash);
}

/* The summary a record carries, from its predecessor's (section 9). */
static void record_summary(const struct so_lineage_record *prev, struct so_lineage_record *r)
{
    if (prev) {
        r->sum_round = prev->sum_round; r->sum_open = prev->sum_open; r->sum_target = prev->sum_target;
        r->sum_author = prev->sum_author; r->sum_witness = prev->sum_witness;
        r->sum_leader = prev->sum_leader; r->sum_standby = prev->sum_standby;
        for (int k = 0; k < 3; k++) r->sum_generation[k] = prev->sum_generation[k];
    } else {
        r->sum_round = r->sum_open = r->sum_target = r->sum_author = r->sum_witness = 0;
        r->sum_leader = 0; r->sum_standby = 1;
        for (int k = 0; k < 3; k++) r->sum_generation[k] = 0;
    }
    if (r->kind == SO_LIN_GENESIS && r->kernel < 3) r->sum_generation[r->kernel] = r->generation;
    else if (r->kind == SO_LIN_ROUND) {
        r->sum_round = r->round; r->sum_open = 1; r->sum_target = r->kernel;
        r->sum_author = r->author; r->sum_witness = r->witness;
    } else if (r->kind == SO_LIN_DECISION) {
        r->sum_open = 0;
        if (r->decision == SO_DECIDE_ACCEPT) r->sum_generation[r->kernel] = r->generation;
    } else if (r->kind == SO_LIN_PROBATION && r->decision == SO_PROBATION_ROLLED_BACK)
        r->sum_generation[r->kernel] = r->generation;
    else if (r->kind == SO_LIN_LEAD) { r->sum_leader = r->author; r->sum_standby = r->witness; }
}

/* A generation number comes back after a rollback: the next accepted round
   gets it again with another image. The newest record of the number is the
   one the lineage means. */
static const struct mach_generation *generation_find(unsigned k, uint32_t gen)
{
    for (uint32_t i = owner.ngen[k]; i-- > 0;)
        if (owner.gens[k][i].generation == gen) return &owner.gens[k][i];
    return 0;
}

/* The append rule of section 9 for record r after the head; 0 or the reason. */
static const char *record_rule(const struct so_lineage_record *r)
{
    const struct so_lineage_record *p = owner.count ? &owner.head : 0;
    if (r->kind < SO_LIN_GENESIS || r->kind > SO_LIN_TASK) return "unknown kind";
    if (r->kind == SO_LIN_GENESIS) return "GENESIS is written by the installer";
    if (r->kind == SO_LIN_TASK) {
#ifdef MACH_MODELS
        return task_rule(r);
#else
        return "TASK is written by the user";
#endif
    }
    if (!p) return "the chain starts with GENESIS records";
    if (r->kernel > 2 || r->author > 2 || r->witness > 2) return "kernel out of range";
    if (r->kind == SO_LIN_ROUND) {
        if (p->sum_open) return "a round is open";
        if (r->round != p->sum_round + 1) return "not the next round";
        if (r->kernel == r->author || r->kernel == r->witness || r->author == r->witness)
            return "target, author and witness must be three different kernels";
        return 0;
    }
    if (r->kind == SO_LIN_BUILD || r->kind == SO_LIN_CHECK || r->kind == SO_LIN_DECISION) {
        if (!p->sum_open || r->round != p->sum_round) return "no such open round";
        if (r->kernel != p->sum_target) return "not the round's target";
    }
    if (r->kind == SO_LIN_BUILD)
        return r->writer == (r->decision == SO_ROLE_AUTHOR ? p->sum_author : p->sum_witness) &&
                       (r->decision == SO_ROLE_AUTHOR || r->decision == SO_ROLE_WITNESS)
                   ? 0 : "BUILD writer is not the round's author or witness";
    if (r->kind == SO_LIN_CHECK)
        return r->writer == p->sum_witness ? 0 : "CHECK writer is not the round's witness";
    if (r->kind == SO_LIN_DECISION) {
        if (r->author != p->sum_author || r->witness != p->sum_witness) return "roles differ from the round's";
        if (r->writer != p->sum_author && r->writer != p->sum_witness) return "only the author or the witness decides";
        if (r->decision == SO_DECIDE_ACCEPT) {
            if (r->generation != p->sum_generation[r->kernel] + 1) return "accepted generation is not the next one";
            int ab = 0, wb = 0, ck = 0;
            for (uint32_t i = 0; i < owner.nround; i++) {
                const struct mach_round_record *x = &owner.round[i];
                int same = mach_same(x->source, r->source_hash, 32) && mach_same(x->image, r->image_hash, 32);
                if (x->kind == SO_LIN_BUILD && x->decision == SO_ROLE_AUTHOR && same) ab = 1;
                if (x->kind == SO_LIN_BUILD && x->decision == SO_ROLE_WITNESS && same) wb = 1;
                if (x->kind == SO_LIN_CHECK && x->decision == SO_CHECK_PASS && mach_same(x->image, r->image_hash, 32))
                    ck = 1;
            }
            if (!(ab && wb && ck)) return "accept needs matching author and witness builds and a passing check";
        } else if (r->decision != SO_DECIDE_REJECT && r->decision != SO_DECIDE_ABORT)
            return "unknown decision";
        return 0;
    }
    if (r->kind == SO_LIN_PROBATION) {
        if (r->decision == SO_PROBATION_PASSED)
            return r->generation == p->sum_generation[r->kernel] ? 0 : "not the running generation";
        if (r->decision != SO_PROBATION_ROLLED_BACK) return "unknown probation result";
        return generation_find(r->kernel, r->generation) ? 0 : "rollback to a generation never accepted";
    }
    if (r->author == r->witness) return "bad lead roles";
    if (r->writer == p->sum_leader && r->author != r->writer && p->sum_open)
        return "a planned lead switch while a round is open";
    return 0;
}

/* Fold a record that is on the disk into the owner's caches. */
static void owner_absorb(const struct so_lineage_record *r)
{
    if (r->kind == SO_LIN_ROUND) owner.nround = 0;
    if ((r->kind == SO_LIN_BUILD || r->kind == SO_LIN_CHECK) && owner.nround < MACH_ROUND_RECORDS) {
        struct mach_round_record *x = &owner.round[owner.nround++];
        x->kind = r->kind; x->decision = r->decision;
        mach_copy(x->source, r->source_hash, 32);
        mach_copy(x->image, r->image_hash, 32);
    }
    if (r->kind == SO_LIN_GENESIS && r->kernel == SO_IMAGE_PROTOCOL) {
        mach_copy(owner.protocol, r->image_hash, 32);
        owner.has_protocol = 1;
    }
    if ((r->kind == SO_LIN_GENESIS || (r->kind == SO_LIN_DECISION && r->decision == SO_DECIDE_ACCEPT)) &&
        r->kernel < 3 && owner.ngen[r->kernel] < MACH_MAX_GEN) {
        struct mach_generation *g = &owner.gens[r->kernel][owner.ngen[r->kernel]++];
        g->generation = r->generation;
        g->size = r->image_size;
        mach_copy(g->image, r->image_hash, 32);
    }
    owner.head = *r;
    owner.count = r->index + 1;
#ifdef MACH_MODELS
    arch_absorb(r);
#endif
}

static int record_read(uint32_t i, struct so_lineage_record *r)
{
    if (disk_read(SO_DISK_LINEAGE_LBA + (uint64_t)i * MACH_REC_SECTORS, owner.sector, 1)) return -1;
    uint8_t *raw = (uint8_t *)r;
    mach_copy(raw, owner.sector, MACH_SECTOR);
    for (unsigned s = 1; s < MACH_REC_SECTORS; s++) {
        if (disk_read(SO_DISK_LINEAGE_LBA + (uint64_t)i * MACH_REC_SECTORS + s, owner.sector, 1)) return -1;
        mach_copy(raw + s * MACH_SECTOR, owner.sector, MACH_SECTOR);
    }
    return 0;
}

/* Append a record: CAS against the expected index and hash for protocol
   records, at the head for machinery records. Answer: status, index, hash. */
static int32_t owner_append(struct so_lineage_record *r, unsigned writer, int cas, uint32_t *index, uint8_t *hash)
{
    if (cas) {
        if (r->index != owner.count || !mach_same(r->prev_hash, owner.head.hash, 32)) return -(int32_t)SO_LINEAGE_ECONFLICT;
    } else {
        r->index = owner.count;
        mach_copy(r->prev_hash, owner.head.hash, 32);
    }
    if (owner.count >= SO_LINEAGE_MAX) return -(int32_t)SO_LINEAGE_EIO;
    r->magic = SO_LINEAGE_MAGIC;
    r->version = SO_LINEAGE_VERSION;
    r->writer = writer;
    if (r->reason_length > sizeof r->reason) r->reason_length = sizeof r->reason;
    if (r->trust_length > sizeof r->trust) r->trust_length = sizeof r->trust;
    const char *why = record_rule(r);
    if (why) {
        mach_print("LINEAGE kernel=%s refuse kind=%u round=%u writer=%s: %s\n", mach_kname(MACH_SELF), r->kind,
                   r->round, mach_kname(writer), why);
        return -(int32_t)SO_LINEAGE_EPERM;
    }
    record_summary(&owner.head, r);
    mach_zero(r->pad1, sizeof r->pad1);
    record_hash(r);
    uint8_t *raw = (uint8_t *)r;
    for (unsigned s = 0; s < MACH_REC_SECTORS; s++) mach_copy(owner.buf + s * MACH_SECTOR, raw + s * MACH_SECTOR, MACH_SECTOR);
    if (disk_write(SO_DISK_LINEAGE_LBA + (uint64_t)owner.count * MACH_REC_SECTORS, owner.buf, MACH_REC_SECTORS))
        return -(int32_t)SO_LINEAGE_EIO;
    owner_absorb(r);
#ifdef MACH_MODELS
    owner_model_follow(r);
#endif
    char h[17];
    mach_hex(h, r->hash, 8);
    mach_print("LINEAGE kernel=%s append index=%u kind=%u round=%u subject=%s gen=%u decision=%u writer=%s hash=%s\n",
               mach_kname(MACH_SELF), r->index, r->kind, r->round, mach_kname(r->kernel), r->generation,
               r->decision, mach_kname(writer), h);
    *index = r->index;
    mach_copy(hash, r->hash, 32);
    if (r->kind == SO_LIN_PROBATION && r->decision == SO_PROBATION_PASSED && owner.cell[r->kernel].probation) {
        owner.cell[r->kernel].probation = 0;
        if (slot_cell_write(r->kernel)) return -(int32_t)SO_LINEAGE_EIO;
    }
    return 0;
}

/* Read a slot image into owner.buf and check it; size or < 0. */
static int64_t slot_load(unsigned k, unsigned s, const struct mach_generation *g)
{
    uint64_t lba = SO_DISK_SLOT_LBA + (2ull * k + s) * SO_DISK_SLOT_SECTORS;
    if (disk_read(lba, owner.sector, 1)) return -(int32_t)SO_LINEAGE_EIO;
    struct so_slot_header h;
    mach_copy(&h, owner.sector, sizeof h);
    if (h.magic != SO_SLOT_MAGIC || h.kernel != k || h.generation != g->generation || h.size != g->size ||
        h.size + MACH_SECTOR > (uint64_t)SO_DISK_SLOT_SECTORS * MACH_SECTOR || h.size > owner.buf_bytes)
        return -(int32_t)SO_LINEAGE_EINTEGRITY;
    uint32_t sectors = (uint32_t)((h.size + MACH_SECTOR - 1) / MACH_SECTOR);
    if (disk_read(lba + 1, owner.buf, sectors)) return -(int32_t)SO_LINEAGE_EIO;
    uint8_t digest[32];
    sha256_buf(owner.buf, h.size, digest);
    if (!mach_same(digest, g->image, 32) || !mach_same(h.hash, g->image, 32)) return -(int32_t)SO_LINEAGE_EINTEGRITY;
    return (int64_t)h.size;
}

/* Whether slot s holds generation g: the number alone is not enough, since
   a slot may keep an image of the same number that was rolled back. */
static int slot_holds(unsigned k, unsigned s, const struct mach_generation *g)
{
    uint64_t lba = SO_DISK_SLOT_LBA + (2ull * k + s) * SO_DISK_SLOT_SECTORS;
    if (disk_read(lba, owner.sector, 1)) return 0;
    struct so_slot_header h;
    mach_copy(&h, owner.sector, sizeof h);
    return h.magic == SO_SLOT_MAGIC && h.kernel == k && h.generation == g->generation && h.size == g->size &&
           mach_same(h.hash, g->image, 32);
}

/* ---- the build mailbox (section 11), this kernel's own ---- */
static volatile struct so_build_mailbox *mailbox(void)
{
    return (volatile struct so_build_mailbox *)(uintptr_t)(SO_BUILD_BASE + MACH_SELF * SO_BUILD_STRIDE);
}
static uint32_t mail_next;
static uint32_t mail_submit(uint32_t op)
{
    volatile struct so_build_mailbox *m = mailbox();
    m->magic = SO_BUILD_MAGIC;
    m->operation = op;
    m->kernel = MACH_SELF;
    uint32_t id = ++mail_next + (uint32_t)MACH_SELF * 0x10000000u;
    __atomic_store_n(&m->request, id, __ATOMIC_RELEASE);
    return id;
}
static int mail_done(uint32_t id) { return __atomic_load_n(&mailbox()->done, __ATOMIC_ACQUIRE) == id; }

/* Install a generation into the inactive slot from the store (FETCH). */
static int32_t slot_install(unsigned k, const struct mach_generation *g)
{
    volatile struct so_build_mailbox *m = mailbox();
    for (int i = 0; i < 32; i++) m->image_hash[i] = g->image[i];
    uint32_t id = mail_submit(SO_BUILD_OP_FETCH);
    for (uint64_t spin = 0; !mail_done(id); spin++) {
        if (spin > 4000000000ull) return -(int32_t)SO_LINEAGE_EIO;
        __asm__ volatile("pause");
    }
    if (m->status || m->image_size != g->size || g->size > owner.buf_bytes) return -(int32_t)SO_LINEAGE_EINTEGRITY;
    const uint8_t *img = (const uint8_t *)(uintptr_t)(SO_BUILD_BASE + MACH_SELF * SO_BUILD_STRIDE + SO_BUILD_IMAGE_OFFSET);
    uint8_t digest[32];
    sha256_buf(img, g->size, digest);
    if (!mach_same(digest, g->image, 32)) return -(int32_t)SO_LINEAGE_EINTEGRITY;
    unsigned s = owner.cell[k].active ^ 1;
    struct so_slot_header h;
    mach_zero(&h, sizeof h);
    h.magic = SO_SLOT_MAGIC; h.kernel = k; h.generation = g->generation; h.size = g->size;
    mach_copy(h.hash, g->image, 32);
    h.crc = mach_crc32c(&h, sizeof h);
    mach_zero(owner.buf, MACH_SECTOR);
    mach_copy(owner.buf, &h, sizeof h);
    mach_copy(owner.buf + MACH_SECTOR, img, g->size);
    uint32_t sectors = 1 + (g->size + MACH_SECTOR - 1) / MACH_SECTOR;
    if (disk_write(SO_DISK_SLOT_LBA + (2ull * k + s) * SO_DISK_SLOT_SECTORS, owner.buf, sectors))
        return -(int32_t)SO_LINEAGE_EIO;
    owner.cell[k].generation[s] = g->generation;
    owner.cell[k].active = s;
    owner.cell[k].probation = 1;
    owner.cell[k].rollback = 0;
    if (slot_cell_write(k)) return -(int32_t)SO_LINEAGE_EIO;
    mach_print("SLOT kernel=%s install subject=%s slot=%u gen=%u probation=1\n", mach_kname(MACH_SELF),
               mach_kname(k), s, g->generation);
    return 0;
}

/* slot_start: the lineage decides the generation (section 10). */
static int32_t owner_slot_start(unsigned k, uint32_t gen, uint32_t *cpus)
{
    if (k > 2 || k == MACH_SELF) return -22;
    if (gen != owner.head.sum_generation[k]) return -(int32_t)SO_LINEAGE_EPERM;
#ifdef MACH_MODELS
    owner_model_drop(k); /* a restarted kernel holds no model */
#endif
    const struct mach_generation *g = generation_find(k, gen);
    if (!g) return -(int32_t)SO_LINEAGE_ENOENT;
    int s = -1;
    for (unsigned i = 0; i < 2; i++)
        if (owner.cell[k].generation[i] == gen && slot_holds(k, i, g)) s = (int)i;
    if (s < 0) {
        int32_t rc = slot_install(k, g);
        if (rc) return rc;
        s = (int)owner.cell[k].active;
    } else if ((unsigned)s != owner.cell[k].active || owner.cell[k].rollback) {
        /* restoring an accepted generation: switch the cell back, no marks */
        owner.cell[k].active = (uint32_t)s;
        owner.cell[k].probation = 0;
        owner.cell[k].rollback = 0;
        if (slot_cell_write(k)) return -(int32_t)SO_LINEAGE_EIO;
    }
    int64_t size = slot_load(k, (unsigned)s, g);
    if (size < 0) {
        mach_print("SLOT kernel=%s refuse subject=%s slot=%d gen=%u: image does not match lineage\n",
                   mach_kname(MACH_SELF), mach_kname(k), s, gen);
        return (int32_t)size;
    }
    int32_t rc = mach_start(k, gen, (uint64_t)(uintptr_t)owner.buf, (uint64_t)size);
    mach_print("SLOT kernel=%s start subject=%s slot=%d gen=%u rc=%d\n", mach_kname(MACH_SELF), mach_kname(k), s,
               gen, rc);
    if (rc < 0) return -(int32_t)SO_LINEAGE_EIO;
    *cpus = (uint32_t)rc;
    return 0;
}

static int32_t owner_slot_stop(uint32_t arg, uint32_t *cpus)
{
    unsigned k = arg & 0xFF;
    if (k > 2 || (arg & ~(0xFFu | (uint32_t)SO_SLOT_RESET))) return -22;
#ifdef MACH_MODELS
    owner_model_drop(k);
#endif
    if (arg & SO_SLOT_RESET) {
        if (owner.reset_port < 0) return -38;
        owner.cell[k].rollback = 1;
        if (slot_cell_write(k)) return -(int32_t)SO_LINEAGE_EIO;
        mach_print("SLOT kernel=%s rollback-mark subject=%s; machine reset\n", mach_kname(MACH_SELF), mach_kname(k));
        __asm__ volatile("outb %0, %1" ::"a"((uint8_t)owner.reset_value), "Nd"((uint16_t)owner.reset_port));
        for (;;) __asm__ volatile("pause");
    }
    if (k == MACH_SELF) return -22;
    int32_t rc = mach_stop(k);
    mach_print("SLOT kernel=%s stop subject=%s rc=%d\n", mach_kname(MACH_SELF), mach_kname(k), rc);
    if (rc < 0) return -(int32_t)SO_LINEAGE_EIO;
    *cpus = (uint32_t)rc;
    return 0;
}

/* Carry out one request at the owner. ans gets the answer bytes. */
static uint32_t owner_execute(unsigned origin, uint32_t op, uint32_t arg, uint32_t arg2, uint8_t *bytes,
                              uint32_t len, uint8_t *ans)
{
    int32_t status = 0;
    uint32_t n = 4;
    if (!owner.ready) status = -(int32_t)SO_LINEAGE_EIO;
    else if (op == MOP_READ) {
        uint32_t i = arg == SO_LINEAGE_HEAD ? (owner.count ? owner.count - 1 : 0) : arg;
        if (i >= owner.count) status = -(int32_t)SO_LINEAGE_ENOENT;
        else if (record_read(i, (struct so_lineage_record *)(ans + 4))) status = -(int32_t)SO_LINEAGE_EIO;
        else n = 4 + (uint32_t)SO_LINEAGE_RECORD_SIZE;
    } else if (op == MOP_WRITE) {
        if (len != SO_LINEAGE_RECORD_SIZE) status = -22;
        else {
            struct so_lineage_record *r = (struct so_lineage_record *)(void *)bytes;
            int machinery = r->kind == SO_LIN_BUILD || r->kind == SO_LIN_CHECK || r->kind == SO_LIN_LEAD;
            uint32_t index = 0;
            /* a protocol LEAD is the leader's planned switch: only this
               kernel's own protocol may give its lead away, to another */
            if (r->kind == SO_LIN_LEAD && (origin != MACH_SELF || r->author == MACH_SELF || r->author > 2 ||
                                           r->witness > 2))
                status = -(int32_t)SO_LINEAGE_EPERM;
            else
                status = owner_append(r, origin, !machinery, &index, ans + 8);
            mach_copy(ans + 4, &index, 4);
            n = 40;
            if (!status && r->kind == SO_LIN_LEAD) owner.handover = 1 + r->author + 4 * r->witness;
        }
    } else if (op == MOP_STOP || op == MOP_START) {
        uint32_t cpus = 0;
        status = op == MOP_STOP ? owner_slot_stop(arg, &cpus) : owner_slot_start(arg, arg2, &cpus);
        mach_copy(ans + 4, &cpus, 4);
        n = 8;
    }
#ifdef MACH_MODELS
    else if (op >= 6 && op <= 8) {
        (void)arg2;
        return obs_execute(op, arg, bytes, len, ans);
    }
#endif
    else status = -22;
    mach_copy(ans, &status, 4);
    return n;
}

/* Open the disk as its owner: reset the device, set up the queue, read the
   cells and verify the whole chain. */
static int owner_open(void)
{
    const struct so_ptable *t = mach_ptable();
    int bdf = -1;
    owner.reset_port = -1;
    for (unsigned i = 0; i < t->ndevice; i++) {
        if (t->devices[i].type == SO_DEV_VIRTIO_BLK) bdf = t->devices[i].port;
        if (t->devices[i].type == SO_DEV_RESET) {
            owner.reset_port = t->devices[i].port;
            owner.reset_value = (int)t->devices[i].mmio;
        }
    }
    if (bdf < 0) return -1;
    if (!owner.queue) {
        owner.queue = mach_pages(4);
        owner.hdr = owner.queue + VBLK_QUEUE_BYTES;
        owner.status = owner.hdr + 64;
        owner.sector = mach_pages(1);
        owner.buf_bytes = (uint32_t)(SO_DISK_SLOT_SECTORS * MACH_SECTOR);
        owner.buf = mach_pages(owner.buf_bytes / 4096);
        if (!owner.queue || !owner.sector || !owner.buf) return -2;
    }
    if (vblk_probe(&owner.v, (uint16_t)bdf)) return -3;
    mach_device_writable(owner.v.region_base, owner.v.region_size);
    if (vblk_init(&owner.v, owner.queue)) return -4;
    if (disk_read(SO_DISK_HEADER_LBA, owner.sector, 1)) return -5;
    struct so_disk_header dh;
    mach_copy(&dh, owner.sector, sizeof dh);
    if (dh.magic != SO_DISK_MAGIC || dh.version != SO_DISK_VERSION || dh.lineage_lba != SO_DISK_LINEAGE_LBA) return -6;
    if (cell_pick(SO_DISK_LEAD_LBA, &owner.lead, sizeof owner.lead, offsetof(struct so_lead_cell, crc),
                  &owner.lead_at))
        return -7;
    for (unsigned k = 0; k < 3; k++)
        if (cell_pick(SO_DISK_CELL_LBA + 2 * k, &owner.cell[k], sizeof owner.cell[k], offsetof(struct so_slot_cell, crc),
                      &owner.cell_at[k]))
            mach_zero(&owner.cell[k], sizeof owner.cell[k]);
    owner.count = 0;
    owner.nround = 0;
    owner.has_protocol = 0;
    for (unsigned k = 0; k < 3; k++) owner.ngen[k] = 0;
    mach_zero(&owner.head, sizeof owner.head);
#ifdef MACH_MODELS
    arch_reset();
#endif
    static struct so_lineage_record r;
    for (uint32_t i = 0; i < SO_LINEAGE_MAX; i++) {
        if (record_read(i, &r)) return -8;
        if (r.magic != SO_LINEAGE_MAGIC) break;
        uint8_t h[32];
        sha256_buf(&r, SO_LINEAGE_HASHED, h);
        if (r.version != SO_LINEAGE_VERSION || r.index != i || !mach_same(h, r.hash, 32) ||
            !mach_same(r.prev_hash, owner.head.hash, 32)) {
            mach_print("LINEAGE kernel=%s chain ends at %u: damaged record\n", mach_kname(MACH_SELF), i);
            break;
        }
        owner_absorb(&r);
    }
    owner.ready = 1;
#ifdef MACH_MODELS
    obs_open();
#endif
    char h[17];
    mach_hex(h, owner.head.hash, 8);
    mach_print("LINEAGE kernel=%s owner records=%u head=%s round=%u open=%u gens=%u,%u,%u leader=%s\n",
               mach_kname(MACH_SELF), owner.count, h, owner.head.sum_round, owner.head.sum_open,
               owner.head.sum_generation[0], owner.head.sum_generation[1], owner.head.sum_generation[2],
               mach_kname(owner.head.sum_leader));
    return 0;
}

/* After boot (section 9): a slot the loader started because of a mark is
   made the active one and recorded as a rollback. */
static void owner_after_boot(const struct so_boot_state *bs)
{
    for (unsigned k = 0; k < 3; k++) {
        if (!(bs->marks[k] & 7) || !bs->generation[k]) continue;
        owner.cell[k].active = bs->slot[k];
        owner.cell[k].probation = 0;
        owner.cell[k].rollback = 0;
        if (slot_cell_write(k)) { mach_print("SLOT kernel=%s cell write failed\n", mach_kname(MACH_SELF)); continue; }
        static struct so_lineage_record r;
        mach_zero(&r, sizeof r);
        r.kind = SO_LIN_PROBATION;
        r.kernel = k;
        r.generation = bs->generation[k];
        r.decision = SO_PROBATION_ROLLED_BACK;
        static const char why[] = "boot";
        mach_copy(r.reason, why, 4);
        r.reason_length = 4;
        uint32_t index;
        uint8_t hash[32];
        int32_t rc = owner_append(&r, MACH_SELF, 0, &index, hash);
        mach_print("SLOT kernel=%s after-boot subject=%s slot=%u gen=%u marks=%u probation-record=%d\n",
                   mach_kname(MACH_SELF), mach_kname(k), bs->slot[k], bs->generation[k], bs->marks[k], rc);
    }
}

/* A lead change: the new leader owns the disk and records the roles. */
static int owner_take_lead(unsigned standby)
{
    int rc = owner_open();
    if (rc) { mach_print("LINEAGE kernel=%s cannot open the disk: %d\n", mach_kname(MACH_SELF), rc); return rc; }
    static struct so_lineage_record r;
    mach_zero(&r, sizeof r);
    r.kind = SO_LIN_LEAD;
    r.author = MACH_SELF;
    r.witness = standby;
    static const char why[] = "leader silent";
    mach_copy(r.reason, why, sizeof why - 1);
    r.reason_length = sizeof why - 1;
    uint32_t index;
    uint8_t hash[32];
    int32_t s = owner_append(&r, MACH_SELF, 0, &index, hash);
    if (!s && lead_cell_write(MACH_SELF, standby)) s = -(int32_t)SO_LINEAGE_EIO;
    mach_print("LEAD kernel=%s leader=%s standby=%s record=%d\n", mach_kname(MACH_SELF), mach_kname(MACH_SELF),
               mach_kname(standby), s);
    return s;
}

/* A planned lead switch (section 9): after the LEAD record is on the disk
   and its answer went to the protocol, the old owner writes the lead cell,
   closes the disk and names the new leader in the partition table. */
static void owner_hand_over(void)
{
    uint32_t h = owner.handover - 1;
    unsigned leader = h & 3, standby = h >> 2;
    owner.handover = 0;
    int rc = lead_cell_write(leader, standby);
    owner.ready = 0;
    mach_set_leader(leader, standby);
    mach_print("LEAD kernel=%s hands over leader=%s standby=%s cell=%d\n", mach_kname(MACH_SELF),
               mach_kname(leader), mach_kname(standby), rc);
}

/* The new leader of a planned switch takes the table and the disk. */
static void owner_take_planned(void)
{
    owner.took = 1;
    mach_take_table();
    int rc = owner_open();
    mach_print("LEAD kernel=%s took the lead as planned: disk %d\n", mach_kname(MACH_SELF), rc);
}

/* ---- the requesting side ---- */
enum { L_FREE = 0, L_NEW, L_MAIL, L_READY, L_FORWARDED, L_MODEL };
struct mach_local {
    uint32_t state, id, op, arg, arg2, len, mail, sent_to;
    uint32_t mverdict; /* the witness's model: 0 did not review, 1 accepts, 2 rejects */
    uint64_t sent_at;  /* mach_ticks when it went to the leader */
    uint8_t bytes[SO_LINEAGE_RECORD_SIZE];
};
static struct mach_local local[MACH_LOCAL];
static uint8_t mach_scratch[sizeof(struct so_machine_header) + SO_LINEAGE_RECORD_SIZE + 64];

static unsigned mach_leader(void) { return mach_ptable()->leader; }

/* A request forwarded to the leader dies with the leader's memory: a leader
   that halts, restarts, replays for a long time or drops it never answers.
   Such a request is given up after MACH_FORWARD_TICKS with an I/O error, so
   it leaves this kernel's request table and the module's debt instead of
   filling both for good. A leader that has answered nothing for
   MACH_DEAF_TICKS while requests waited is deaf: the kernel's silence rule
   treats it as silent, and the successor replaces it (spec section 3). */
#define MACH_FORWARD_TICKS (300u * SO_TICK_HZ)
#define MACH_DEAF_TICKS (120u * SO_TICK_HZ)
static uint64_t mach_ticks;  /* calls of mach_poll: one per timer tick */
static uint64_t fwd_since;   /* the oldest request the leader owes since its last answer; 0 none */
static unsigned fwd_leader;
static int fwd_deaf;

static int mach_leader_deaf(void) { return fwd_deaf && mach_leader() != MACH_SELF; }

/* the answer of a request that cannot be carried out: the status, and the
   size the operation's answer has */
static void local_fail(struct mach_local *l, int32_t status);

/* A request of this kernel's protocol module. 0 accepted, -11 queue full. */
static int mach_submit(uint32_t id, uint32_t op, uint32_t arg, uint32_t arg2, const uint8_t *bytes, uint32_t len)
{
    for (unsigned i = 0; i < MACH_LOCAL; i++) {
        struct mach_local *l = &local[i];
        if (l->state != L_FREE) continue;
        l->id = id; l->op = op; l->arg = arg; l->arg2 = arg2; l->len = len;
        if (len > sizeof l->bytes) return -22;
        mach_copy(l->bytes, bytes, len);
        l->state = L_NEW;
        return 0;
    }
    return -11;
}

static void local_answer(struct mach_local *l, const uint8_t *ans, uint32_t n)
{
#ifdef MACH_MODELS
    if ((l->id & 0xF0000000u) == 0xF0000000u) { /* the machinery's own request (observe.h) */
        internal_answer(l->op, ans, n);
        l->state = L_FREE;
        return;
    }
#endif
    mach_answer(l->id, ans, n);
    l->state = L_FREE;
}

static void local_fail(struct mach_local *l, int32_t status)
{
    uint8_t ans[40];
    mach_zero(ans, sizeof ans);
    mach_copy(ans, &status, 4);
    local_answer(l, ans, l->op == MOP_WRITE ? 40 : l->op == MOP_STOP || l->op == MOP_START ? 8 : 4);
}

/* An answer to a forwarded request came back (or, on time, went into the
   journal): the request is done here, and the leader is not deaf. */
static void mach_forget(uint32_t id)
{
    fwd_since = 0;
    fwd_deaf = 0;
    for (unsigned i = 0; i < MACH_LOCAL; i++)
        if (local[i].state == L_FORWARDED && local[i].id == id) local[i].state = L_FREE;
}

/* A request the module still waits for although no request of this
   instance carries it (time after a restart): it waits for its answer like
   a forwarded one and is given up the same way. */
static void mach_adopt(uint32_t id, uint32_t op)
{
    for (unsigned i = 0; i < MACH_LOCAL; i++) {
        struct mach_local *l = &local[i];
        if (l->state != L_FREE && l->id == id) return;
    }
    for (unsigned i = 0; i < MACH_LOCAL; i++) {
        struct mach_local *l = &local[i];
        if (l->state != L_FREE) continue;
        mach_zero(l, sizeof *l);
        l->id = id; l->op = op; l->state = L_FORWARDED; l->sent_to = mach_leader(); l->sent_at = mach_ticks;
        return;
    }
}

/* BUILD and CHECK records are completed here, through this kernel's own
   mailbox, before they go to the owner. */
static void local_mail_start_plain(struct mach_local *l)
{
    struct so_lineage_record *r = (struct so_lineage_record *)(void *)l->bytes;
    volatile struct so_build_mailbox *m = mailbox();
    m->target = r->kernel;
    m->generation = r->generation;
    m->task_class = r->task_class;
    for (int i = 0; i < 32; i++) { m->base_hash[i] = 0; m->source_hash[i] = 0; m->image_hash[i] = 0; }
    for (int i = 0; i < 64; i++) m->patch[i] = 0;
    uint32_t op;
    if (r->kind == SO_LIN_BUILD) {
        op = SO_BUILD_OP_BUILD;
        if (r->decision == SO_ROLE_AUTHOR) {
            for (int i = 0; i < 32; i++) m->base_hash[i] = r->source_hash[i];
            for (uint32_t i = 0; i < r->reason_length && i < 63; i++) m->patch[i] = r->reason[i];
        } else
            for (int i = 0; i < 32; i++) m->source_hash[i] = r->source_hash[i];
    } else {
        op = SO_BUILD_OP_CHECK;
        for (int i = 0; i < 32; i++) { m->source_hash[i] = r->source_hash[i]; m->image_hash[i] = r->image_hash[i]; }
    }
    l->mail = mail_submit(op);
    l->state = L_MAIL;
    mach_print("BUILD kernel=%s request=%u op=%u subject=%s\n", mach_kname(MACH_SELF), l->mail, op,
               mach_kname(r->kernel));
}

#ifdef MACH_MODELS
#include "models.h"
#endif
static void local_mail_start(struct mach_local *l)
{
    l->mverdict = 0;
#ifdef MACH_MODELS
    const struct so_lineage_record *r = (const struct so_lineage_record *)(const void *)l->bytes;
    if (model_task(r)) { model_begin(l, 1); return; }
    if (model_on() && r->kind == SO_LIN_CHECK) { model_begin(l, 0); return; }
#endif
    local_mail_start_plain(l);
}

static int local_mail_finish(struct mach_local *l)
{
    if (!mail_done(l->mail)) return 0;
    struct so_lineage_record *r = (struct so_lineage_record *)(void *)l->bytes;
    volatile struct so_build_mailbox *m = mailbox();
    char h[17];
    if (r->kind == SO_LIN_BUILD) {
        if (m->status) {
            int32_t status = -(int32_t)SO_LINEAGE_EIO;
            mach_print("BUILD kernel=%s request=%u failed status=%u\n", mach_kname(MACH_SELF), l->mail, m->status);
            uint8_t ans[40];
            mach_zero(ans, sizeof ans);
            mach_copy(ans, &status, 4);
            local_answer(l, ans, 40);
            return 1;
        }
        for (int i = 0; i < 32; i++) {
            r->source_hash[i] = m->source_hash[i]; r->image_hash[i] = m->image_hash[i]; r->tool_hash[i] = m->tool_hash[i];
        }
        r->image_size = m->image_size;
        mach_hex(h, r->image_hash, 8);
        mach_print("BUILD kernel=%s request=%u role=%s image=%s size=%u\n", mach_kname(MACH_SELF), l->mail,
                   r->decision == SO_ROLE_AUTHOR ? "author" : "witness", h, r->image_size);
    } else {
        r->decision = m->status == 0 ? SO_CHECK_PASS : SO_CHECK_REJECT;
        uint32_t n = m->reason_length < sizeof r->reason ? m->reason_length : sizeof r->reason;
        uint32_t at = 0;
        if (l->mverdict == 2) { /* the witness's model votes against: the check fails */
            static const char w[] = "witness model rejects; ";
            for (; at < sizeof w - 1; at++) r->reason[at] = (uint8_t)w[at];
            r->decision = SO_CHECK_REJECT;
        }
        if (n > sizeof r->reason - at) n = sizeof r->reason - at;
        for (uint32_t i = 0; i < n; i++) r->reason[at + i] = m->reason[i];
        r->reason_length = at + n;
        for (int i = 0; i < 32; i++) r->tool_hash[i] = m->tool_hash[i];
        mach_print("CHECK kernel=%s request=%u result=%s\n", mach_kname(MACH_SELF), l->mail,
                   r->decision == SO_CHECK_PASS ? "pass" : "reject");
    }
    l->state = L_READY;
    return 1;
}

/* Progress this kernel's requests; returns nonzero when anything moved. */
static int mach_poll(void)
{
    int moved = 0;
    mach_ticks++;
    if (mach_leader() != fwd_leader) { fwd_leader = mach_leader(); fwd_since = 0; fwd_deaf = 0; }
    if (fwd_since && !fwd_deaf && mach_leader() != MACH_SELF && mach_ticks - fwd_since > MACH_DEAF_TICKS) {
        fwd_deaf = 1;
        mach_print("MACHINE kernel=%s leader=%s deaf: no answer for %u s\n", mach_kname(MACH_SELF),
                   mach_kname(mach_leader()), (unsigned)((mach_ticks - fwd_since) / SO_TICK_HZ));
    }
#ifdef MACH_TAKE_BY_POLL
    /* a kernel whose table page it can remap itself takes a planned lead
       here; graph's Lisp side does it first and asks (operation 23) */
    if (mach_leader() != MACH_SELF) owner.took = 0;
    if (mach_available && !owner.ready && !owner.took && mach_leader() == MACH_SELF) {
        owner_take_planned();
        moved = 1;
    }
#endif
#ifdef MACH_MODELS
    if (!ms.l && !ms.condense) moved |= model_follow(0);
    if (mach_leader() == MACH_SELF && owner.ready) {
        obs_load();
        moved |= condense_step();
    }
#endif
    for (unsigned i = 0; i < MACH_LOCAL; i++) {
        struct mach_local *l = &local[i];
#ifdef MACH_MODELS
        if (l->state == L_MODEL) moved |= model_step(l);
#endif
        if (l->state == L_NEW) {
            const struct so_lineage_record *r = (const void *)l->bytes;
            if (!mach_available) {
                int32_t status = -38;
                local_answer(l, (const uint8_t *)&status, 4);
            } else if (l->op == MOP_WRITE && l->len == SO_LINEAGE_RECORD_SIZE &&
                       (r->kind == SO_LIN_BUILD || r->kind == SO_LIN_CHECK))
                local_mail_start(l);
            else
                l->state = L_READY;
            moved = 1;
        }
        if (l->state == L_MAIL) moved |= local_mail_finish(l);
        if (l->state == L_FORWARDED && l->sent_to != mach_leader()) l->state = L_READY;
        if (l->state == L_FORWARDED && mach_ticks - l->sent_at > MACH_FORWARD_TICKS) {
            mach_print("MACHINE kernel=%s request %u op=%u to %s unanswered for %u s: given up\n",
                       mach_kname(MACH_SELF), l->id, l->op, mach_kname(l->sent_to), MACH_FORWARD_TICKS / SO_TICK_HZ);
            local_fail(l, -(int32_t)SO_LINEAGE_EIO);
            moved = 1;
        }
        if (l->state == L_READY) {
            unsigned lead = mach_leader();
            if (lead == MACH_SELF && owner.ready) {
                uint32_t n = owner_execute(MACH_SELF, l->op, l->arg, l->arg2, l->bytes, l->len, mach_scratch);
                local_answer(l, mach_scratch, n);
                if (owner.handover) owner_hand_over();
            } else if (lead != MACH_SELF) {
                struct so_machine_header h = {MACH_SELF, l->id, l->op, l->arg, l->arg2, l->len};
                mach_copy(mach_scratch, &h, sizeof h);
                mach_copy(mach_scratch + sizeof h, l->bytes, l->len);
                if (mach_send(lead, SO_TYPE_MACHINE_REQ, mach_scratch, (uint32_t)sizeof h + l->len) == 0) {
                    l->state = L_FORWARDED;
                    l->sent_to = lead;
                    l->sent_at = mach_ticks;
                    if (!fwd_since) fwd_since = mach_ticks;
                }
            }
            moved = 1;
        }
    }
    return moved;
}

/* A machine request letter at the owner: carry it out and answer. */
static void mach_serve(const uint8_t *payload, uint32_t len)
{
    struct so_machine_header h;
    if (len < sizeof h) return;
    mach_copy(&h, payload, sizeof h);
    if (h.length != len - sizeof h || h.length > SO_LINEAGE_RECORD_SIZE || h.origin > 2) return;
    static uint8_t req[SO_LINEAGE_RECORD_SIZE];
    mach_copy(req, payload + sizeof h, h.length);
    uint32_t n;
    if (mach_leader() != MACH_SELF || !owner.ready) {
        int32_t status = -(int32_t)SO_LINEAGE_EIO;
        mach_zero(mach_scratch + sizeof h, 8);
        mach_copy(mach_scratch + sizeof h, &status, 4);
        n = h.operation == MOP_WRITE ? 40 : h.operation == MOP_READ || h.operation >= 6 ? 4 : 8;
    } else
        n = owner_execute(h.origin, h.operation, h.argument, h.argument2, req, h.length, mach_scratch + sizeof h);
    h.length = n;
    mach_copy(mach_scratch, &h, sizeof h);
    if (mach_send(h.origin, SO_TYPE_MACHINE_ANS, mach_scratch, (uint32_t)sizeof h + n))
        mach_print("MACHINE kernel=%s answer to %s dropped: ring full\n", mach_kname(MACH_SELF), mach_kname(h.origin));
}

/* A machine answer letter for one of this kernel's forwarded requests. */
static void mach_answered(const uint8_t *payload, uint32_t len)
{
    struct so_machine_header h;
    if (len < sizeof h) return;
    mach_copy(&h, payload, sizeof h);
    if (h.length != len - sizeof h || h.origin != MACH_SELF) return;
    fwd_since = 0;
    fwd_deaf = 0;
    for (unsigned i = 0; i < MACH_LOCAL; i++)
        if (local[i].state == L_FORWARDED && local[i].id == h.request) {
            local_answer(&local[i], payload + sizeof h, h.length);
            return;
        }
}

/* At kernel start: a lineage disk exists when the table names one; the
   leader opens it. */
static void mach_init(const struct so_boot_state *bs)
{
    const struct so_ptable *t = mach_ptable();
    mach_available = 0;
    for (unsigned i = 0; i < t->ndevice; i++)
        if (t->devices[i].type == SO_DEV_VIRTIO_BLK) mach_available = 1;
#ifdef MACH_MODELS
    model_init();
#endif
    if (!mach_available || mach_leader() != MACH_SELF) return;
    int rc = owner_open();
    if (rc) { mach_print("LINEAGE kernel=%s cannot open the disk: %d\n", mach_kname(MACH_SELF), rc); return; }
    if (bs) owner_after_boot(bs);
}
#pragma GCC diagnostic pop
#endif
