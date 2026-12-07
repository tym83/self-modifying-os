/* Graph's WAMR platform adapter. One active pair owns an instance per call. */
#ifndef SELFOS_GRAPH_MODULE_HOST_H
#define SELFOS_GRAPH_MODULE_HOST_H
#include "../../../shared/gen/selfos.h"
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
    /* 0: no lineage disk, requests are answered -38 when polled; 1: the
       kernel's machinery answers them (spec sections 6 and 10) */
    int service;
    /* the peers this kernel hears now, set by the scheduler before each
       poll; the debt's presence_mask holds what the module was told */
    uint32_t hears;
};

/* Request states inside the debt: queued for the machinery, handed to it, answered. */
enum { REQUEST_QUEUED = 0, REQUEST_DISPATCHED = 1, REQUEST_ANSWERED = 2 };

static uint8_t *amae_range(struct amae_host *host, uint32_t offset, uint32_t length)
{
    uint32_t available;
    uint8_t *base = host->memory(host->engine, &available);
    if (!base || offset > available || length > available - offset) return NULL;
    return base + offset;
}

static int32_t amae_import(struct amae_host *host, unsigned operation,
                           uint64_t first, uint32_t second, uint32_t third, uint32_t fourth)
{
    struct amae_debt *debt = &host->debt;
    uint8_t *bytes;
    switch (operation) {
    case 0:
        if (second != 1 || fourth > sizeof debt->outgoing[0].bytes) return -22;
        bytes = amae_range(host, third, fourth);
        if (!bytes) return -22;
        if (debt->out_count >= AMAE_QUEUE) {
            debt->blocked = 1; debt->blocked_peer = (uint32_t)first;
            return 0;
        }
        {
            struct amae_letter *output = debt->outgoing + debt->out_count;
            output->peer = (uint32_t)first;
            output->kind = second;
            output->length = fourth;
            memcpy(output->bytes, bytes, fourth);
            debt->out_count++;
        }
        return 1;
    case 1:
        for (unsigned n = 0; n < debt->timer_count; n++)
            if (debt->timers[n] == first) return 0;
        if (debt->timer_count >= AMAE_QUEUE) return -11;
        debt->timers[debt->timer_count++] = first;
        return 0;
    case 2: case 3: case 4: case 5:
        if (operation == 3 && (third > sizeof debt->requests[0].bytes || !amae_range(host, second, third)))
            return -22;
        if (debt->request_count >= AMAE_QUEUE) return -11;
        for (unsigned n = 0; n < debt->request_count; n++)
            if (debt->requests[n].id == (uint32_t)first) return -22;
        {
            struct amae_request *request = debt->requests + debt->request_count;
            memset(request, 0, sizeof *request);
            request->id = (uint32_t)first;
            request->operation = operation;
            request->argument = second;
            request->argument2 = operation == 5 ? third : 0;
            request->state = REQUEST_QUEUED;
            if (operation == 3) {
                /* the record is captured now: the module may reuse its memory */
                request->length = third;
                memcpy(request->bytes, amae_range(host, second, third), third);
                request->argument = 0;
            }
        }
        debt->request_count++;
        return 0;
    case 6:
        bytes = amae_range(host, second, third);
        if (!bytes || first < 1 || first > 3) return -22;
        host->console((uint32_t)first, bytes, third);
        return 0;
    default:
        return -38;
    }
}

static int amae_deliver(struct amae_host *host, const void *bytes, uint32_t length,
                        uint32_t *code)
{
    uint32_t buffer;
    if (host->call(host->engine, "amae_alloc", 1, &length, &buffer)) return -1;
    uint8_t *target = amae_range(host, buffer, length);
    if (!target || buffer % 4) return -1;
    memcpy(target, bytes, length);
    uint32_t parameters[] = {buffer, length};
    if (host->call(host->engine, "amae_step", 2, parameters, code)) return -1;
    host->debt.more = *code == SO_AMAE_MORE;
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
