/* time: the machinery under the protocol module, on the executor's effects
   path (never during replay). The shared code is shared/machine/machinery.h;
   these are its hooks. Answers to this kernel's own module go to the
   recorder, which journals them, so replay sees every answer. */
#include "kernel.h"

#define MACH_SELF SO_KERNEL_TIME
/* a forwarded request is answered by a journaled MACHINE_ANS letter that
   the fold hands to the module; the effects side forgets it once sent */
#define MACH_FORGET_FORWARDED 1
#define MACH_TAKE_BY_POLL 1
static const struct so_ptable *mach_ptable(void) { return ptable; }
#define mach_print kprintf
static void *mach_pages(unsigned n)
{
    void *p = page_alloc(n);
    if (p) memset(p, 0, (usize)n * 4096);
    return p;
}
static int mach_send(unsigned to, unsigned type, const void *p, uint32_t len)
{
    time_send_system(to, (u16)type, p, len);
    return 0;
}
static int32_t mach_stop(unsigned k) { return partition_stop((u8)k); }
static int32_t mach_start(unsigned k, uint32_t gen, uint64_t addr, uint64_t size)
{
    return partition_start_image((u8)k, gen, addr, size);
}
static void mach_answer(uint32_t id, const uint8_t *p, uint32_t len) { time_post_answer(id, p, len); }
static void mach_device_writable(uint64_t base, uint64_t size) { paging_make_writable(base, size); }
/* a planned lead switch: time names the new leader and stops writing the table */
static void mach_set_leader(unsigned leader, unsigned standby)
{
    ptable->leader = (u8)leader;
    ptable->successor = (u8)standby;
    ptable_seal(ptable);
}
static void mach_take_table(void) { paging_make_writable(SO_PTABLE_ADDR, 4096); }
#include "../../shared/machine/machinery.h"

void machine_init(const struct so_boot_state *bs) { mach_init(bs); }

/* The protocol module is checked like a kernel image: the leader compares the
   module in the image store with the hash its GENESIS record names, and a
   module that does not match runs no further step. */
void machine_check_protocol(void)
{
    if (!owner.ready || !owner.has_protocol) return;
    const struct so_image *pm = image_find(ptable, (u8)SO_IMAGE_PROTOCOL, 1);
    if (!pm) return;
    uint8_t digest[32];
    sha256_buf((const void *)pm->base, pm->size, digest);
    char h[17];
    mach_hex(h, digest, 8);
    if (mach_same(digest, owner.protocol, 32)) {
        kprintf("PROTOCOL kernel=time module %s matches its lineage record\n", h);
        return;
    }
    kprintf("PROTOCOL kernel=time refuse: module %s does not match its lineage record\n", h);
    protocol_close();
}
int machine_submit(const struct proto_request_out *r)
{
    return mach_submit(r->id, r->op, r->arg, r->arg2, r->bytes, r->len);
}
void machine_poll(void) { (void)mach_poll(); }
void machine_serve(const u8 *payload, u32 len) { mach_serve(payload, len); }
