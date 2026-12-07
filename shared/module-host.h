/* Engine-independent Amae host state. No pointers occur in transferable debt. */
#ifndef SELFOS_MODULE_HOST_H
#define SELFOS_MODULE_HOST_H
#include <stdint.h>
#include <string.h>
#include "gen/selfos.h"

#define AMAE_QUEUE 16
struct amae_letter {
    uint32_t peer, kind, length;
    uint8_t bytes[4096];
};
struct amae_request { uint32_t id, operation, argument; };
struct amae_debt {
    uint64_t now, timers[AMAE_QUEUE];
    uint32_t timer_count, request_count, in_count, out_count;
    uint32_t more, blocked_peer;
    struct amae_request requests[AMAE_QUEUE];
    struct amae_letter incoming[AMAE_QUEUE], outgoing[AMAE_QUEUE];
};
struct amae_host {
    struct amae_debt debt;
    void *engine;
    uint8_t *(*memory)(void *, uint32_t *);
    int (*call)(void *, const char *, unsigned, const uint32_t *, uint32_t *);
    void (*console)(uint32_t, const uint8_t *, uint32_t);
};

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
        if (!p) return -14;
        if (s->out_count == AMAE_QUEUE) { s->blocked_peer = (uint32_t)a; return 0; }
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
        if (op == 3 && !amae_range(h, b, c)) return -14;
        if (s->request_count == AMAE_QUEUE) return -11;
        for (unsigned i = 0; i < s->request_count; i++)
            if (s->requests[i].id == (uint32_t)a) return -22;
        s->requests[s->request_count++] = (struct amae_request){(uint32_t)a, op, b};
        return 0;
    }
    if (op == 6) {
        uint8_t *p = amae_range(h, b, c);
        if (!p || a < 1 || a > 3) return -14;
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

/* One event per work item. The scheduler supplies time; imports cannot read it. */
static int amae_poll(struct amae_host *h, uint64_t now, uint32_t *result)
{
    struct amae_debt *s = &h->debt;
    uint8_t event[4140];
    memset(event, 0, sizeof event);
    struct so_event *header = (void *)event;
    header->time_ns = s->now = now;
    uint32_t length;
    unsigned timer = 0;
    if (s->request_count) {
        header->kind = SO_EVENT_ANSWER;
        struct so_event_answer answer = {s->requests[0].id, 4};
        int32_t unavailable = -38;
        memcpy(event + 16, &answer, sizeof answer);
        memcpy(event + 24, &unavailable, 4);
        length = 28;
    } else {
        while (timer < s->timer_count && s->timers[timer] > now) timer++;
        if (timer < s->timer_count) {
            header->kind = SO_EVENT_TIMER;
            memcpy(event + 16, &s->timers[timer], 8);
            length = 24;
        } else if (s->in_count) {
            header->kind = SO_EVENT_LETTER;
            struct amae_letter *letter = &s->incoming[0];
            struct so_event_letter body = {letter->peer, letter->kind, letter->length};
            memcpy(event + 16, &body, sizeof body);
            memcpy(event + 28, letter->bytes, letter->length);
            length = (28 + letter->length + 3) & ~3u;
        } else if (s->blocked_peer && s->out_count < AMAE_QUEUE) {
            header->kind = SO_EVENT_SPACE;
            memcpy(event + 16, &s->blocked_peer, 4);
            length = 20;
        } else if (s->more) {
            header->kind = SO_EVENT_CONTINUE;
            length = 16;
        } else return 0;
    }
    if (amae_deliver(h, event, length, result)) return -1;
    if (*result > 1) return -1;
    if (header->kind == SO_EVENT_ANSWER) {
        s->request_count--;
        memmove(s->requests, s->requests + 1, s->request_count * sizeof s->requests[0]);
    } else if (header->kind == SO_EVENT_TIMER) {
        s->timers[timer] = s->timers[--s->timer_count];
    } else if (header->kind == SO_EVENT_LETTER) {
        s->in_count--;
        memmove(s->incoming, s->incoming + 1, s->in_count * sizeof s->incoming[0]);
    } else if (header->kind == SO_EVENT_SPACE) s->blocked_peer = 0;
    return 1;
}
#endif
