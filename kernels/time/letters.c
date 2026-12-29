/* time: letter rings (shared/spec.md, section 2), sender and receiver sides. */
#include "kernel.h"

static u64 ring_addr(u8 s, u8 d) { return SO_RING_BASE + ((u64)s * 3 + d) * SO_RING_STRIDE; }
static u32 rec_size(u32 len) { return (u32)((SO_LETTER_HDR_SIZE + len + SO_LETTER_ALIGN - 1) & ~(SO_LETTER_ALIGN - 1)); }

void ring_open(struct ring *r, u8 src, u8 dst)
{
    u64 a = ring_addr(src, dst);
    r->h = (volatile struct so_ring_header *)(a + SO_RING_HDR_OFFSET);
    r->data = (volatile u8 *)(a + SO_RING_DATA_OFFSET);
    r->c = (volatile struct so_ring_consumer *)(a + SO_RING_CONS_OFFSET);
    r->src = src;
    r->dst = dst;
}

/* Sender side: keep a valid persisting header, create one otherwise. */
void ring_sender_init(struct ring *r)
{
    if (r->h->magic == SO_RING_MAGIC && r->h->src == r->src && r->h->dst == r->dst)
        return;
    r->h->src = r->src;
    r->h->dst = r->dst;
    r->h->head = 0;
    r->h->next_seq = 1;
    r->h->reset_ack = 0;
    r->h->waiting = 0;
    r->h->full_events = 0;
    r->h->epoch = 1;
    barrier();
    r->h->magic = SO_RING_MAGIC;
}

static void copy_out(volatile u8 *data, u64 pos, const void *src, u32 n)
{
    const u8 *s = src;
    for (u32 i = 0; i < n; i++)
        data[(pos + i) % SO_RING_DATA_SIZE] = s[i];
}

static void copy_in(void *dst, volatile const u8 *data, u64 pos, u32 n)
{
    u8 *d = dst;
    for (u32 i = 0; i < n; i++)
        d[i] = data[(pos + i) % SO_RING_DATA_SIZE];
}

u32 letter_crc(const struct so_letter *h, const void *payload)
{
    struct so_letter t = *h;
    t.crc = 0;
    u32 c = crc32c(0, &t, sizeof t);
    /* continue the same CRC over the payload */
    return crc32c(c, payload, h->payload_len);
}

static u64 space(struct ring *r)
{
    u64 used = r->h->head - READ_ONCE(r->c->tail);
    if (READ_ONCE(r->c->epoch) != r->h->epoch || used > SO_RING_DATA_SIZE)
        return 0; /* receiver has not resynchronised yet */
    return SO_RING_DATA_SIZE - used;
}

/* Returns 0 when published, -1 when the ring is full (letter not taken). */
int ring_send(struct ring *r, u8 kind, u16 type, const void *payload, u32 len, u32 gen)
{
    if (len > SO_LETTER_MAX_PAYLOAD)
        return -1;
    u32 need = rec_size(len);
    if (space(r) < need) {
        r->h->full_events++;
        WRITE_ONCE(r->h->waiting, 1);
        barrier();
        if (space(r) < need)
            return -1;
    }
    struct so_letter h;
    memset(&h, 0, sizeof h);
    h.version = SO_LETTER_VERSION;
    h.src = r->src;
    h.dst = r->dst;
    h.kind = kind;
    h.type = type;
    h.payload_len = len;
    h.epoch = r->h->epoch;
    h.seq = r->h->next_seq;
    h.sender_gen = gen;
    h.crc = letter_crc(&h, payload);
    u64 head = r->h->head;
    copy_out(r->data, head, &h, sizeof h);
    copy_out(r->data, head + sizeof h, payload, len);
    r->h->next_seq = h.seq + 1;
    barrier();
    WRITE_ONCE(r->h->head, head + need);
    return 0;
}

/* Sender side of the reset protocol; returns 1 when the ring was reset. */
int ring_sender_reset_poll(struct ring *r)
{
    u32 req = READ_ONCE(r->c->reset_req);
    if (!req || req != r->h->epoch)
        return 0;
    for (u32 i = 0; i < SO_RING_DATA_SIZE; i++)
        r->data[i] = 0;
    r->h->head = 0;
    r->h->reset_ack = req;
    barrier();
    WRITE_ONCE(r->h->epoch, req + 1);
    return 1;
}

static int corrupt(struct ring *r, struct rx *out, u32 reason)
{
    out->reason = reason;
    WRITE_ONCE(r->c->reset_req, r->c->epoch);
    return RX_CORRUPT;
}

/* Receiver side: one letter, a resync, a corruption or nothing. */
int ring_recv(struct ring *r, struct rx *out)
{
    if (READ_ONCE(r->h->magic) != SO_RING_MAGIC)
        return RX_EMPTY;
    u32 he = READ_ONCE(r->h->epoch);
    if (r->c->reset_req) {
        if (he == r->c->reset_req)
            return RX_EMPTY; /* waiting for the sender */
    }
    if (he != r->c->epoch) {
        r->c->tail = 0;
        r->c->epoch = he;
        r->c->reset_req = 0;
        r->c->flags |= SO_CONS_F_RESYNC;
        r->c->resets++;
        out->hdr.epoch = he;
        return RX_RESYNC;
    }
    u64 head = READ_ONCE(r->h->head);
    barrier();
    u64 tail = r->c->tail;
    if (head == tail)
        return RX_EMPTY;
    u64 avail = head - tail;
    if (avail > SO_RING_DATA_SIZE || avail < SO_LETTER_HDR_SIZE)
        return corrupt(r, out, SO_CORRUPT_BAD_HEADER);
    copy_in(&out->hdr, r->data, tail, sizeof out->hdr);
    struct so_letter *h = &out->hdr;
    if (h->version != SO_LETTER_VERSION || h->src != r->src || h->dst != r->dst ||
        h->payload_len > SO_LETTER_MAX_PAYLOAD || rec_size(h->payload_len) > avail)
        return corrupt(r, out, SO_CORRUPT_BAD_HEADER);
    copy_in(out->payload, r->data, tail + sizeof *h, h->payload_len);
    if (letter_crc(h, out->payload) != h->crc)
        return corrupt(r, out, SO_CORRUPT_BAD_CRC);
    if (h->epoch != r->c->epoch)
        return corrupt(r, out, SO_CORRUPT_BAD_HEADER);
    out->lost = 0;
    if (r->c->flags & SO_CONS_F_RESYNC) {
        if (h->seq <= r->c->last_seq)
            return corrupt(r, out, SO_CORRUPT_BAD_SEQ);
        out->lost = h->seq - r->c->last_seq - 1;
        r->c->lost += out->lost;
        r->c->flags &= ~(u32)SO_CONS_F_RESYNC;
    } else if (h->seq != r->c->last_seq + 1) {
        return corrupt(r, out, SO_CORRUPT_BAD_SEQ);
    }
    r->c->last_seq = h->seq;
    r->c->received++;
    barrier();
    WRITE_ONCE(r->c->tail, tail + rec_size(h->payload_len));
    return RX_OK;
}

/* Receiver side: 1 when the letter at the tail is a system data letter.
   Only peeks at the header; ring_recv still validates the letter. */
int ring_next_is_data(struct ring *r)
{
    if (READ_ONCE(r->h->magic) != SO_RING_MAGIC || READ_ONCE(r->h->epoch) != r->c->epoch || r->c->reset_req)
        return 0;
    u64 head = READ_ONCE(r->h->head);
    barrier();
    u64 tail = r->c->tail;
    if (head - tail < SO_LETTER_HDR_SIZE || head - tail > SO_RING_DATA_SIZE)
        return 0;
    struct so_letter h;
    copy_in(&h, r->data, tail, sizeof h);
    return h.kind == SO_LETTER_KIND_SYSTEM && h.type == SO_TYPE_DATA;
}

/*
 * Receiver side of the full-ring rule: after consuming letters (or after a
 * resync) tell a waiting sender that space is available. Returns 1 when the
 * caller must send VEC_LETTER to the sender's wake CPU.
 */
int ring_space_notice(struct ring *r)
{
    if (!READ_ONCE(r->h->waiting))
        return 0;
    r->c->space_notices++;
    return 1;
}

/* Sender side: a changed notice counter means the receiver made room. */
int ring_space_seen(struct ring *r, u32 *last)
{
    u32 n = READ_ONCE(r->c->space_notices);
    if (n == *last)
        return 0;
    *last = n;
    WRITE_ONCE(r->h->waiting, 0);
    return 1;
}
