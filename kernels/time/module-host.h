/* Time's journal-driven Amae host. Transferable debt contains no pointers. */
#ifndef SELFOS_TIME_MODULE_HOST_H
#define SELFOS_TIME_MODULE_HOST_H
#include <stdint.h>
#include <string.h>
#include "../../shared/gen/selfos.h"

#define AMAE_QUEUE SO_MODULE_QUEUE
#define amae_letter so_module_letter
#define amae_request so_module_request
#define amae_debt so_module_debt
struct amae_host {
    struct amae_debt debt;
    void *engine;
    uint8_t *(*memory)(void *, uint32_t *);
    int (*call)(void *, const char *, unsigned, const uint32_t *, uint32_t *);
    void (*console)(uint32_t, const uint8_t *, uint32_t);
    /* 0: no lineage disk, a polled request is answered -38; 1: the journal
       carries the machinery's answers (spec sections 6 and 10) */
    int service;
    /* the peers this kernel hears now, set by the scheduler before each
       poll; the debt's presence_mask holds what the module was told */
    uint32_t hears;
};

enum { REQUEST_QUEUED = 0, REQUEST_DISPATCHED = 1, REQUEST_ANSWERED = 2 };

static uint8_t *amae_range(struct amae_host *h, uint32_t p, uint32_t n)
{
    uint32_t size = 0;
    uint8_t *memory = h->memory(h->engine, &size);
    return memory && p <= size && n <= size - p ? memory + p : 0;
}

/* Accepted requests stay in debt until their separate answer step succeeds. */
static int32_t amae_import(struct amae_host *h, unsigned op,
                           uint64_t a, uint32_t b, uint32_t c, uint32_t d)
{
    struct amae_debt *s = &h->debt;
    if (op == 0) {
        if (b != 1 || d > 4096) return -22;
        uint8_t *p = amae_range(h, c, d);
        if (!p) return -22;
        if (s->out_count == AMAE_QUEUE) { s->blocked_peer = (uint32_t)a; s->blocked = 1; return 0; }
        struct amae_letter *letter = &s->outgoing[s->out_count++];
        letter->peer = (uint32_t)a; letter->kind = b; letter->length = d;
        memcpy(letter->bytes, p, d);
        return 1;
    }
    if (op == 1) {
        for (unsigned i = 0; i < s->timer_count; i++) if (s->timers[i] == a) return 0;
        if (s->timer_count == AMAE_QUEUE) return -11;
        s->timers[s->timer_count++] = a;
        return 0;
    }
    if (op >= 2 && op <= 5) {
        if (op == 3 && (c > sizeof s->requests[0].bytes || !amae_range(h, b, c))) return -22;
        if (s->request_count == AMAE_QUEUE) return -11;
        for (unsigned i = 0; i < s->request_count; i++)
            if (s->requests[i].id == (uint32_t)a) return -22;
        struct amae_request *r = &s->requests[s->request_count++];
        memset(r, 0, sizeof *r);
        r->id = (uint32_t)a; r->operation = op; r->argument = b; r->state = REQUEST_QUEUED;
        if (op == 5) r->argument2 = c;
        if (op == 3) { r->argument = 0; r->length = c; memcpy(r->bytes, amae_range(h, b, c), c); }
        return 0;
    }
    if (op == 6) {
        uint8_t *p = amae_range(h, b, c);
        if (!p || a < 1 || a > 3) return -22;
        h->console((uint32_t)a, p, c);
        return 0;
    }
    return -38;
}

static int amae_deliver(struct amae_host *h, const void *event, uint32_t length,
                        uint32_t *result)
{
    uint32_t ptr;
    if (h->call(h->engine, "amae_alloc", 1, &length, &ptr)) return -1;
    uint8_t *p = amae_range(h, ptr, length);
    if (!p || (ptr & 3)) return -1;
    memcpy(p, event, length);
    uint32_t args[2] = {ptr, length};
    if (h->call(h->engine, "amae_step", 2, args, result)) return -1;
    h->debt.more = *result == 1;
    return 0;
}

/* One event per call, in the normative order of spec section 6: answer,
   letter, space, presence, due timer, continue; within one kind the oldest
   first (timers: the earliest deadline). Due timers come after the other
   kinds, so a module that keeps re-arming a short timer cannot starve its
   letters. The scheduler supplies time; imports cannot read it. */
static int amae_poll(struct amae_host *host, uint64_t now, uint32_t *code)
{
    struct amae_debt *debt = &host->debt;
    uint8_t bytes[4140];
    memset(bytes, 0, sizeof bytes);
    struct so_event *header = (void *)bytes;
    header->time_ns = now;
    debt->now = now;
    unsigned length = 0;
    unsigned answered = debt->request_count;
    for (unsigned n = 0; n < debt->request_count; n++)
        if (!host->service || debt->requests[n].state == REQUEST_ANSWERED) { answered = n; break; }
    unsigned due = debt->timer_count;
    for (unsigned n = 0; n < debt->timer_count; n++)
        if (debt->timers[n] <= now && (due == debt->timer_count || debt->timers[n] < debt->timers[due])) due = n;
    uint32_t changed = (debt->presence_mask ^ host->hears) & 7;
    unsigned peer = 0;
    while (changed && !(changed & (1u << peer))) peer++;
    if (answered < debt->request_count) {
        struct amae_request *request = debt->requests + answered;
        header->kind = SO_EVENT_ANSWER;
        struct so_event_answer *answer = (void *)(bytes + sizeof *header);
        answer->request = request->id;
        if (host->service) {
            answer->length = request->length;
            memcpy(bytes + sizeof *header + sizeof *answer, request->bytes, request->length);
        } else {
            int32_t unavailable = -38;
            answer->length = sizeof unavailable;
            memcpy(bytes + sizeof *header + sizeof *answer, &unavailable, sizeof unavailable);
        }
        length = (sizeof *header + sizeof *answer + answer->length + 3) & ~3u;
    } else if (debt->in_count) {
        header->kind = SO_EVENT_LETTER;
        struct amae_letter *pending = debt->incoming;
        struct so_event_letter *letter = (void *)(bytes + sizeof *header);
        letter->sender = pending->peer;
        letter->kind = pending->kind;
        letter->length = pending->length;
        length = sizeof *header + sizeof *letter;
        memcpy(bytes + length, pending->bytes, pending->length);
        length = (length + pending->length + 3) & ~3u;
    } else if (debt->blocked && debt->out_count < AMAE_QUEUE) {
        header->kind = SO_EVENT_SPACE;
        struct so_event_space *space = (void *)(bytes + sizeof *header);
        space->instance = debt->blocked_peer;
        length = sizeof *header + sizeof *space;
        /* cleared before the step: a send refused again inside this very
           step blocks anew and earns the next space event */
        debt->blocked = 0;
    } else if (changed) {
        header->kind = SO_EVENT_PRESENCE;
        struct so_event_presence *presence = (void *)(bytes + sizeof *header);
        presence->instance = peer;
        presence->state = (host->hears >> peer) & 1;
        length = sizeof *header + sizeof *presence;
    } else if (due < debt->timer_count) {
        header->kind = SO_EVENT_TIMER;
        struct so_event_timer *timer = (void *)(bytes + sizeof *header);
        timer->deadline_ns = debt->timers[due];
        length = sizeof *header + sizeof *timer;
    } else {
        if (!debt->more) return 0;
        header->kind = SO_EVENT_CONTINUE;
        length = sizeof *header;
    }
    if (amae_deliver(host, bytes, length, code)) return -1;
    if (*code > SO_AMAE_MORE && *code < SO_AMAE_EXIT_BASE) return -1;
    switch (header->kind) {
    case SO_EVENT_ANSWER:
        --debt->request_count;
        for (unsigned n = answered; n < debt->request_count; n++) debt->requests[n] = debt->requests[n + 1];
        break;
    case SO_EVENT_TIMER:
        --debt->timer_count;
        for (unsigned n = due; n < debt->timer_count; n++) debt->timers[n] = debt->timers[n + 1];
        break;
    case SO_EVENT_LETTER:
        --debt->in_count;
        for (unsigned n = 0; n < debt->in_count; n++) debt->incoming[n] = debt->incoming[n + 1];
        break;
    case SO_EVENT_PRESENCE:
        debt->presence_mask ^= 1u << peer;
        break;
    }
    return 1;
}
#endif
