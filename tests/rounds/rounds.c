/* TEST FIXTURES, not a protocol.
 *
 * Until the Amae protocol module exists (milestone 1, part B), rounds in
 * tests are driven by these small WebAssembly modules: one module per
 * scenario, built from this file with -DSCENARIO=<name>, each issuing the
 * spec section 6 imports in a scripted order. They decide nothing on their
 * own; every step is fixed in advance so that tests/m1a.py can check what
 * the kernels' machinery does with it. They are loaded only from the lineage
 * disks that tests/m1a.py writes, never from a real installation.
 *
 * Roles are fixed per scenario: T is the target, A the author, W the witness.
 * Every module instance learns its kernel ID from the start event and plays
 * the role that ID has in the scenario. Progress is printed through the
 * console import (stream 1) as "STEP ..." lines that the test reads.
 */
#include <stdint.h>
#include "../../shared/gen/selfos.h"

#define IMPORT(n) __attribute__((import_module("amae"), import_name(n)))
IMPORT("letter_send") int32_t letter_send(int32_t to, int32_t kind, int32_t ptr, int32_t len);
IMPORT("timer_set") int32_t timer_set(int64_t deadline_ns);
IMPORT("lineage_read") int32_t lineage_read(int32_t request, int32_t index);
IMPORT("lineage_write") int32_t lineage_write(int32_t request, int32_t ptr, int32_t len);
IMPORT("slot_stop") int32_t slot_stop(int32_t request, int32_t kernel);
IMPORT("slot_start") int32_t slot_start(int32_t request, int32_t kernel, int32_t generation);
IMPORT("console") void console(int32_t stream, int32_t ptr, int32_t len);

#define S_ACCEPT 1
#define S_REJECT 2
#define S_ROLLBACK 3
#define S_RESET 4
#define S_LEAD 5
#define S_RULES 6
#define S_SUBSTITUTE 7
#define S_POWERCUT 8
#define S_IDLE 9
#define S_MASKSPIN 10

#if SCENARIO == S_LEAD
enum { T = 2, A = 1, W = 0 };
#else
enum { T = 1, A = 0, W = 2 };
#endif
#if SCENARIO == S_REJECT
#define PATCH "planted-sipi"
#elif SCENARIO == S_ROLLBACK
#define PATCH "crash-30s"
#elif SCENARIO == S_MASKSPIN
#define PATCH "mask-spin"
#else
#define PATCH "graph-rule"
#endif

#define SEC 1000000000ll
#define ECONFLICT (-(int32_t)SO_LINEAGE_ECONFLICT)

void *memcpy(void *d, const void *s, unsigned long n)
{
    uint8_t *a = d;
    const uint8_t *b = s;
    while (n--) *a++ = *b++;
    return d;
}
void *memset(void *d, int c, unsigned long n)
{
    uint8_t *a = d;
    while (n--) *a++ = (uint8_t)c;
    return d;
}
static int same(const void *x, const void *y, unsigned n)
{
    const uint8_t *a = x, *b = y;
    for (unsigned i = 0; i < n; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}

/* ---- console ---- */
static char line[256];
static unsigned line_len;
static void put(const char *s) { while (*s && line_len < sizeof line) line[line_len++] = *s++; }
static void put_int(int64_t v)
{
    char b[24];
    int n = 0;
    uint64_t u = v < 0 ? (uint64_t)-v : (uint64_t)v;
    do b[n++] = (char)('0' + u % 10); while (u /= 10);
    if (v < 0 && line_len < sizeof line) line[line_len++] = '-';
    while (n && line_len < sizeof line) line[line_len++] = b[--n];
}
static void put_hex(const uint8_t *h, unsigned n)
{
    static const char d[] = "0123456789abcdef";
    for (unsigned i = 0; i < n && line_len + 2 <= sizeof line; i++) {
        line[line_len++] = d[h[i] >> 4];
        line[line_len++] = d[h[i] & 15];
    }
}
static void say(void)
{
    console(1, (int32_t)(uintptr_t)line, (int32_t)line_len);
    line_len = 0;
}
static void step_line(const char *s)
{
    put("STEP ");
    put(s);
    say();
}

/* ---- state ---- */
static uint32_t self;
static int64_t now, started_at, mark;
static uint32_t present;
static uint32_t next_id = 1, want;
static int have_answer;
static uint8_t answer[SO_LINEAGE_RECORD_SIZE + 64];
static uint32_t answer_len;
static uint8_t letter[256];
static uint32_t letter_len, letter_from;
static int have_letter;
static int phase;
static struct so_lineage_record head, rec, mine;
static uint8_t base_source[32], cand_source[32], cand_image[32], author_image[32];
static uint32_t cand_size, check_decision;
static uint8_t check_reason[256];
static uint32_t check_reason_len;
static int64_t start_time;
static uint8_t event_buffer[4400];
static volatile int32_t never; /* forces every import into the module (the contract) */

static int32_t status(void)
{
    int32_t s;
    memcpy(&s, answer, 4);
    return s;
}
static void request_failed(const char *what, int32_t rc)
{
    put("STEP request-refused ");
    put(what);
    put(" rc=");
    put_int(rc);
    say();
}
static void read_record(uint32_t index)
{
    want = next_id++;
    have_answer = 0;
    int32_t rc = lineage_read((int32_t)want, (int32_t)index);
    if (rc) request_failed("lineage_read", rc);
}
static void write_record(struct so_lineage_record *r)
{
    want = next_id++;
    have_answer = 0;
    int32_t rc = lineage_write((int32_t)want, (int32_t)(uintptr_t)r, (int32_t)sizeof *r);
    if (rc) request_failed("lineage_write", rc);
}
static void start_slot(uint32_t k, uint32_t gen)
{
    want = next_id++;
    have_answer = 0;
    int32_t rc = slot_start((int32_t)want, (int32_t)k, (int32_t)gen);
    if (rc) request_failed("slot_start", rc);
}
static void stop_slot(uint32_t arg)
{
    want = next_id++;
    have_answer = 0;
    int32_t rc = slot_stop((int32_t)want, (int32_t)arg);
    if (rc) request_failed("slot_stop", rc);
}
static int answered(void) { return have_answer; }
static void take_head(void) { memcpy(&head, answer + 4, sizeof head); }
static void take_record(void) { memcpy(&rec, answer + 4, sizeof rec); }

static void protocol_record(struct so_lineage_record *r, uint32_t kind)
{
    memset(r, 0, sizeof *r);
    r->kind = kind;
    r->index = head.index + 1;
    memcpy(r->prev_hash, head.hash, 32);
    r->round = head.sum_round + (kind == SO_LIN_ROUND ? 1 : 0);
    r->kernel = T;
    r->author = A;
    r->witness = W;
}
static void reason(struct so_lineage_record *r, const char *s)
{
    uint32_t n = 0;
    while (s[n] && n < sizeof r->reason) { r->reason[n] = (uint8_t)s[n]; n++; }
    r->reason_length = n;
}

/* MSG_READY: the author has read the head it will decide against, so the
   witness may write its own DECISION now (see the witness, phase 7). */
enum { MSG_BUILT = 1, MSG_CHECKED = 2, MSG_READY = 3 };
static void send_msg(uint32_t to, uint32_t type)
{
    static uint8_t m[128];
    memcpy(m, &type, 4);
    memcpy(m + 4, cand_source, 32);
    memcpy(m + 36, cand_image, 32);
    memcpy(m + 68, &cand_size, 4);
    memcpy(m + 72, &check_decision, 4);
    int32_t rc = letter_send((int32_t)to, 1, (int32_t)(uintptr_t)m, 76);
    if (rc != 1) request_failed("letter_send", rc);
}
static int got_msg(uint32_t from, uint32_t type)
{
    uint32_t t;
    if (!have_letter || letter_from != from || letter_len < 76) return 0;
    memcpy(&t, letter, 4);
    if (t != type) return 0;
    have_letter = 0;
    memcpy(cand_source, letter + 4, 32);
    memcpy(cand_image, letter + 36, 32);
    memcpy(&cand_size, letter + 68, 4);
    memcpy(&check_decision, letter + 72, 4);
    return 1;
}
static void report_decision(const char *who)
{
    int32_t s = status();
    put("STEP decision-write by=");
    put(who);
    put(s == 0 ? " landed" : s == ECONFLICT ? " conflict" : " refused");
    put(" status=");
    put_int(s);
    say();
}
static void report_head(const char *what)
{
    put("STEP ");
    put(what);
    put(" records=");
    put_int(head.index + 1);
    put(" round=");
    put_int(head.sum_round);
    put(" open=");
    put_int(head.sum_open);
    put(" kind=");
    put_int(head.kind);
    put(" decision=");
    put_int(head.decision);
    put(" gens=");
    put_int(head.sum_generation[0]);
    put(",");
    put_int(head.sum_generation[1]);
    put(",");
    put_int(head.sum_generation[2]);
    put(" leader=");
    put_int(head.sum_leader);
    say();
}

/* ---- the author ---- */
__attribute__((unused)) static int author(void)
{
    switch (phase) {
    case 0:
        if (now < started_at + 20 * SEC || (present & 7) != 7) return 0;
        read_record(SO_LINEAGE_HEAD);
        phase = 1;
        return 1;
    case 1:
        if (!answered()) return 0;
        take_head();
        report_head("author-head");
        if (head.sum_round >= 1 && !head.sum_open) { phase = 90; return 1; }
        read_record(T); /* the target's GENESIS record: its current source */
        phase = 2;
        return 1;
    case 2:
        if (!answered()) return 0;
        take_record();
        memcpy(base_source, rec.source_hash, 32);
        protocol_record(&mine, SO_LIN_ROUND);
        write_record(&mine);
        phase = 3;
        return 1;
    case 3:
        if (!answered()) return 0;
        if (status()) { request_failed("ROUND", status()); phase = 99; return 1; }
        put("STEP round-open round=1 target=");
        put_int(T);
        put(" author=");
        put_int(A);
        put(" witness=");
        put_int(W);
        put(" patch=" PATCH);
        say();
        memset(&mine, 0, sizeof mine);
        mine.kind = SO_LIN_BUILD;
        mine.round = 1;
        mine.kernel = T;
        mine.generation = 2;
        mine.decision = SO_ROLE_AUTHOR;
        mine.author = A;
        mine.witness = W;
        memcpy(mine.source_hash, base_source, 32);
        reason(&mine, PATCH);
        write_record(&mine);
        phase = 4;
        return 1;
    case 4: {
        if (!answered()) return 0;
        if (status()) { request_failed("BUILD author", status()); phase = 99; return 1; }
        uint32_t index;
        memcpy(&index, answer + 4, 4);
        read_record(index);
        phase = 5;
        return 1;
    }
    case 5:
        if (!answered()) return 0;
        take_record();
        memcpy(cand_source, rec.source_hash, 32);
        memcpy(cand_image, rec.image_hash, 32);
        cand_size = rec.image_size;
        put("STEP author-built image=");
        put_hex(cand_image, 32);
        put(" source=");
        put_hex(cand_source, 32);
        say();
        send_msg(W, MSG_BUILT);
        phase = 6;
        return 1;
    case 6:
        if (!got_msg(W, MSG_CHECKED)) return 0;
        if (check_decision != SO_CHECK_PASS) { step_line("author-sees-reject"); phase = 99; return 1; }
        /* both the author and the witness decide now, against the same head:
           the witness read it before sending CHECKED, the author reads it
           here and tells the witness before either of them writes */
        read_record(SO_LINEAGE_HEAD);
        phase = 7;
        return 1;
    case 7:
        if (!answered()) return 0;
        take_head();
        protocol_record(&mine, SO_LIN_DECISION);
        mine.generation = 2;
        mine.decision = SO_DECIDE_ACCEPT;
        memcpy(mine.source_hash, cand_source, 32);
        memcpy(mine.image_hash, cand_image, 32);
        mine.image_size = cand_size;
        reason(&mine, "author and witness builds match, the check passes");
        send_msg(W, MSG_READY);
        write_record(&mine);
        phase = 8;
        return 1;
    case 8:
        if (!answered()) return 0;
        report_decision("author");
        read_record(SO_LINEAGE_HEAD);
        phase = 9;
        return 1;
    case 9:
        if (!answered()) return 0;
        take_head();
        report_head("after-decision");
        if (head.sum_generation[T] != 2) { step_line("not-accepted"); phase = 99; return 1; }
        mark = now;
        phase = 10;
        return 1;
    case 10:
        if (SCENARIO == S_POWERCUT && now < mark + 15 * SEC) return 0;
        start_slot(T, 2);
        phase = 11;
        return 1;
    case 11:
        if (!answered()) return 0;
        put("STEP started target=");
        put_int(T);
        put(" gen=2 status=");
        put_int(status());
        say();
        start_time = now;
        phase = 12;
        return 1;
    case 12: /* probation */
        if (SCENARIO == S_RESET) {
            if (now < start_time + 20 * SEC) return 0;
            step_line("machine-rollback requested");
            stop_slot(T | (uint32_t)SO_SLOT_RESET);
            phase = 99;
            return 1;
        }
        if (SCENARIO == S_ROLLBACK || SCENARIO == S_MASKSPIN) {
            /* the probation test, scripted: the new generation fails when
               it falls silent, or, for a kernel that keeps beating, when
               the test's deadline passes without a pass: 30 s for
               the masked spin (it hangs 20 s after boot), 45 s for the
               crash (it falls silent only after 30 s) */
            int silent = now > start_time + 10 * SEC && !(present & (1u << T));
            if (!silent && now < start_time + (SCENARIO == S_MASKSPIN ? 30 : 45) * SEC) return 0;
            put("STEP probation-failed reason=");
            put(silent ? "silent" : "no-answer");
            say();
            read_record(SO_LINEAGE_HEAD);
            phase = 20;
            return 1;
        }
        if (now < start_time + (SCENARIO == S_POWERCUT ? 15 : 20) * SEC || !(present & (1u << T))) return 0;
        read_record(SO_LINEAGE_HEAD);
        phase = 13;
        return 1;
    case 13:
        if (!answered()) return 0;
        take_head();
        protocol_record(&mine, SO_LIN_PROBATION);
        mine.round = head.sum_round;
        mine.generation = 2;
        mine.decision = SO_PROBATION_PASSED;
        reason(&mine, "present through probation");
        write_record(&mine);
        phase = 14;
        return 1;
    case 14:
        if (!answered()) return 0;
        put("STEP probation-passed status=");
        put_int(status());
        say();
        phase = 99;
        return 1;
    case 20:
        if (!answered()) return 0;
        take_head();
        protocol_record(&mine, SO_LIN_PROBATION);
        mine.round = head.sum_round;
        mine.generation = 1;
        mine.decision = SO_PROBATION_ROLLED_BACK;
        reason(&mine, "probation failed");
        write_record(&mine);
        phase = 21;
        return 1;
    case 21:
        if (!answered()) return 0;
        if (status()) { request_failed("PROBATION", status()); phase = 99; return 1; }
        start_slot(T, 1);
        phase = 22;
        return 1;
    case 22:
        if (!answered()) return 0;
        put("STEP rollback-by-init status=");
        put_int(status());
        say();
        phase = 99;
        return 1;
    case 90: /* after a reboot: the lineage tells what happened */
        if (SCENARIO == S_POWERCUT && head.sum_generation[T] == 2 && head.kind == SO_LIN_DECISION) {
            step_line("resume-after-power-cut");
            mark = now;
            phase = 10;
            return 1;
        }
        report_head("after-reboot");
        phase = 99;
        return 1;
    }
    return 0;
}

/* ---- the witness ---- */
__attribute__((unused)) static int witness(void)
{
    switch (phase) {
    case 0:
        if (!got_msg(A, MSG_BUILT)) return 0;
        memcpy(author_image, cand_image, 32);
        memset(&mine, 0, sizeof mine);
        mine.kind = SO_LIN_BUILD;
        mine.round = 1;
        mine.kernel = T;
        mine.generation = 2;
        mine.decision = SO_ROLE_WITNESS;
        mine.author = A;
        mine.witness = W;
        memcpy(mine.source_hash, cand_source, 32);
        write_record(&mine);
        phase = 1;
        return 1;
    case 1: {
        if (!answered()) return 0;
        if (status()) { request_failed("BUILD witness", status()); phase = 99; return 1; }
        uint32_t index;
        memcpy(&index, answer + 4, 4);
        read_record(index);
        phase = 2;
        return 1;
    }
    case 2:
        if (!answered()) return 0;
        take_record();
        put("STEP witness-built image=");
        put_hex(rec.image_hash, 32);
        put(same(rec.image_hash, author_image, 32) ? " matches-author" : " differs-from-author");
        say();
        memset(&mine, 0, sizeof mine);
        mine.kind = SO_LIN_CHECK;
        mine.round = 1;
        mine.kernel = T;
        mine.generation = 2;
        mine.task_class = 1;
        mine.author = A;
        mine.witness = W;
        memcpy(mine.source_hash, cand_source, 32);
        memcpy(mine.image_hash, rec.image_hash, 32);
        write_record(&mine);
        phase = 3;
        return 1;
    case 3: {
        if (!answered()) return 0;
        if (status()) { request_failed("CHECK", status()); phase = 99; return 1; }
        uint32_t index;
        memcpy(&index, answer + 4, 4);
        read_record(index);
        phase = 4;
        return 1;
    }
    case 4:
        if (!answered()) return 0;
        take_record();
        check_decision = rec.decision;
        check_reason_len = rec.reason_length < sizeof check_reason ? rec.reason_length : sizeof check_reason;
        memcpy(check_reason, rec.reason, check_reason_len);
        put("STEP checked result=");
        put(check_decision == SO_CHECK_PASS ? "pass" : "reject");
        say();
        /* the head of this decision is read before the author hears of the
           check, so the author cannot write a DECISION first */
        read_record(SO_LINEAGE_HEAD);
        phase = 5;
        return 1;
    case 5:
        if (!answered()) return 0;
        take_head();
        protocol_record(&mine, SO_LIN_DECISION);
        mine.generation = 2;
        memcpy(mine.source_hash, cand_source, 32);
        memcpy(mine.image_hash, author_image, 32);
        mine.image_size = cand_size;
        if (check_decision == SO_CHECK_PASS) {
            mine.decision = SO_DECIDE_ACCEPT;
            reason(&mine, "author and witness builds match, the check passes");
        } else {
            mine.decision = SO_DECIDE_REJECT;
            memcpy(mine.reason, check_reason, check_reason_len);
            mine.reason_length = check_reason_len;
            /* the trust bytes are the protocol's: the author loses trust */
            static const char trust[] = "author=time trust=-1 candidate rejected by the checker";
            memcpy(mine.trust, trust, sizeof trust - 1);
            mine.trust_length = sizeof trust - 1;
        }
        send_msg(A, MSG_CHECKED);
        if (check_decision == SO_CHECK_PASS) {
            /* the author decides too: write only once it has read the same
               head, so the race on the lineage is decided by the owner's
               compare-and-swap and not by which kernel answers faster */
            phase = 7;
            return 1;
        }
        write_record(&mine);
        phase = 6;
        return 1;
    case 7:
        if (!got_msg(A, MSG_READY)) return 0;
        write_record(&mine);
        phase = 6;
        return 1;
    case 6:
        if (!answered()) return 0;
        report_decision("witness");
        phase = 99;
        return 1;
    }
    return 0;
}

/* ---- scenario: the owner's rules, without builds ---- */
__attribute__((unused)) static int rules(void)
{
    if (self != A) return 0;
    switch (phase) {
    case 0:
        if (now < started_at + 20 * SEC || (present & 7) != 7) return 0;
        read_record(SO_LINEAGE_HEAD);
        phase = 1;
        return 1;
    case 1:
        if (!answered()) return 0;
        take_head();
        report_head("rules-head");
        protocol_record(&mine, SO_LIN_ROUND);
        mine.witness = A; /* author and witness the same kernel */
        write_record(&mine);
        phase = 2;
        return 1;
    case 2:
        if (!answered()) return 0;
        put("STEP rule same-author-witness status="); put_int(status()); say();
        protocol_record(&mine, SO_LIN_GENESIS);
        mine.generation = 1;
        write_record(&mine);
        phase = 3;
        return 1;
    case 3:
        if (!answered()) return 0;
        put("STEP rule genesis-from-protocol status="); put_int(status()); say();
        protocol_record(&mine, SO_LIN_ROUND);
        write_record(&mine);
        phase = 4;
        return 1;
    case 4:
        if (!answered()) return 0;
        put("STEP rule round-open status="); put_int(status()); say();
        read_record(SO_LINEAGE_HEAD);
        phase = 5;
        return 1;
    case 5:
        if (!answered()) return 0;
        take_head();
        protocol_record(&mine, SO_LIN_DECISION);
        mine.generation = 2;
        mine.decision = SO_DECIDE_ACCEPT;
        write_record(&mine);
        phase = 6;
        return 1;
    case 6:
        if (!answered()) return 0;
        put("STEP rule accept-without-two-kernels status="); put_int(status()); say();
        protocol_record(&mine, SO_LIN_DECISION);
        mine.index = head.index; /* prepared against an older head */
        mine.decision = SO_DECIDE_ABORT;
        write_record(&mine);
        phase = 7;
        return 1;
    case 7:
        if (!answered()) return 0;
        put("STEP rule stale-head status="); put_int(status()); say();
        read_record(4000);
        phase = 8;
        return 1;
    case 8:
        if (!answered()) return 0;
        put("STEP rule read-beyond-head status="); put_int(status()); say();
        start_slot(T, 2);
        phase = 9;
        return 1;
    case 9:
        if (!answered()) return 0;
        put("STEP rule start-unaccepted-generation status="); put_int(status()); say();
        mark = now;
        phase = 10;
        return 1;
    case 10: /* the witness does not answer: the round is aborted on the step limit */
        if (now < mark + 20 * SEC) return 0;
        step_line("witness-silent step-limit");
        read_record(SO_LINEAGE_HEAD);
        phase = 11;
        return 1;
    case 11:
        if (!answered()) return 0;
        take_head();
        protocol_record(&mine, SO_LIN_DECISION);
        mine.decision = SO_DECIDE_ABORT;
        reason(&mine, "witness silent: step limit");
        write_record(&mine);
        phase = 12;
        return 1;
    case 12:
        if (!answered()) return 0;
        put("STEP rule abort status="); put_int(status()); say();
        read_record(SO_LINEAGE_HEAD);
        phase = 13;
        return 1;
    case 13:
        if (!answered()) return 0;
        take_head();
        report_head("rules-done");
        phase = 99;
        return 1;
    }
    return 0;
}

/* ---- scenario: restoring a substituted previous image ---- */
__attribute__((unused)) static int substitute(void)
{
    if (self != A) return 0;
    switch (phase) {
    case 0:
        if (now < started_at + 20 * SEC || (present & 7) != 7) return 0;
        read_record(SO_LINEAGE_HEAD);
        phase = 1;
        return 1;
    case 1:
        if (!answered()) return 0;
        take_head();
        report_head("substitute-head");
        if (head.sum_generation[T] != 2) { phase = 99; return 1; }
        protocol_record(&mine, SO_LIN_PROBATION);
        mine.round = head.sum_round;
        mine.generation = 1;
        mine.decision = SO_PROBATION_ROLLED_BACK;
        reason(&mine, "restore generation 1");
        write_record(&mine);
        phase = 2;
        return 1;
    case 2:
        if (!answered()) return 0;
        start_slot(T, 1);
        phase = 3;
        return 1;
    case 3:
        if (!answered()) return 0;
        put("STEP restore-substituted status="); put_int(status()); say();
        phase = 99;
        return 1;
    }
    return 0;
}

/* ---- scenario: the lead switch, then a round under the new leader ---- */
__attribute__((unused)) static int lead(void)
{
    if (phase < 100) {
        /* wait until the lineage names this scenario's author as the leader */
        if (phase == 0) {
            if (now < mark + 5 * SEC) return 0;
            mark = now;
            read_record(SO_LINEAGE_HEAD);
            phase = 1;
            return 1;
        }
        if (!answered()) return 0;
        take_head();
        if (head.sum_leader != A) { phase = 0; return 0; }
        report_head("lead-head");
        phase = 100;
        return 1;
    }
    phase -= 100;
    int r = self == A ? author() : witness();
    phase += 100;
    return r;
}

static int run(void)
{
#if SCENARIO == S_RULES
    return rules();
#elif SCENARIO == S_SUBSTITUTE
    return substitute();
#elif SCENARIO == S_IDLE
    return 0;
#elif SCENARIO == S_LEAD
    if (self == T) return 0;
    if (self == W && phase < 100) phase = 100; /* the witness only answers */
    return lead();
#else
    if (self == A) return author();
    if (self == W) return witness();
    return 0;
#endif
}

/* ---- the Amae ABI ---- */
__attribute__((export_name("amae_init"))) int32_t amae_init(void)
{
    if (never) {
        letter_send(0, 0, 0, 0);
        timer_set(0);
        lineage_read(0, 0);
        lineage_write(0, 0, 0);
        slot_stop(0, 0);
        slot_start(0, 0, 0);
        console(0, 0, 0);
    }
    return 0;
}

__attribute__((export_name("amae_alloc"))) int32_t amae_alloc(int32_t size)
{
    return size > 0 && (uint32_t)size <= sizeof event_buffer ? (int32_t)(uintptr_t)event_buffer : 0;
}

__attribute__((export_name("amae_step"))) int32_t amae_step(int32_t ptr, int32_t len)
{
    const uint8_t *e = (const uint8_t *)(uintptr_t)ptr;
    struct so_event h;
    if (len < (int32_t)sizeof h) return 2;
    memcpy(&h, e, sizeof h);
    if ((int64_t)h.time_ns > now) now = (int64_t)h.time_ns;
    const uint8_t *body = e + sizeof h;
    switch (h.kind) {
    case SO_EVENT_START: {
        /* an interface version this module does not know: refuse to start */
        struct so_event_start_prefix prefix;
        memcpy(&prefix, body, sizeof prefix);
        if (prefix.interface_version != SO_AMAE_INTERFACE_VERSION) return SO_AMAE_UNSUPPORTED_VERSION;
        /* arguments: "protocol" and the kernel ID in decimal */
        uint32_t n;
        memcpy(&n, body + 8, 4);
        unsigned off = 8 + 4 + ((n + 3) & ~3u);
        uint32_t m;
        memcpy(&m, body + off, 4);
        self = m ? (uint32_t)(body[off + 4] - '0') : 0;
        started_at = now;
        mark = now;
        present = 1u << self;
        put("STEP fixture=" PATCH " scenario=");
        put_int(SCENARIO);
        put(" kernel=");
        put_int(self);
        say();
        timer_set(now + SEC);
        break;
    }
    case SO_EVENT_TIMER:
        timer_set(now + SEC);
        break;
    case SO_EVENT_ANSWER: {
        struct so_event_answer a;
        memcpy(&a, body, sizeof a);
        if (a.request == want && a.length <= sizeof answer) {
            memcpy(answer, body + sizeof a, a.length);
            answer_len = a.length;
            have_answer = 1;
        }
        break;
    }
    case SO_EVENT_LETTER: {
        struct so_event_letter l;
        memcpy(&l, body, sizeof l);
        if (l.length <= sizeof letter) {
            memcpy(letter, body + sizeof l, l.length);
            letter_len = l.length;
            letter_from = l.sender;
            have_letter = 1;
        }
        break;
    }
    case SO_EVENT_PRESENCE: {
        struct so_event_presence p;
        memcpy(&p, body, sizeof p);
        if (p.instance < 3) {
            if (p.state) present |= 1u << p.instance;
            else present &= ~(1u << p.instance);
        }
        break;
    }
    default:
        break;
    }
    for (int i = 0; i < 16 && run(); i++)
        ;
    return 0;
}
