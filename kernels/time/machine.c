/* time: the machinery under the protocol module, on the executor's effects
   path (never during replay). The shared code is shared/machine/machinery.h;
   these are its hooks. Answers to this kernel's own module go to the
   recorder, which journals them, so replay sees every answer. */
#include "kernel.h"

#define MACH_SELF SO_KERNEL_TIME
/* a forwarded request is answered by a journaled MACHINE_ANS letter that
   the fold hands to the module; the effects of that entry forget it here
   (machine_forwarded_done), and one the leader never answers is given up
   with an answer that goes through the journal like any other */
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
/* the model slot (shared/machine/models.h): the model CPU runs on time's page
   tables and the job lives in time's image */
#define MACH_MODELS 1
#include "../../shared/infer/worker.h"
struct model_job time_model_job;
#define MACH_MODEL_JOB (&time_model_job)
i32 model_cpu_start(u32 apic);
void model_cpu_stop(u32 apic);
static int32_t mach_model_cpu_start(uint32_t apic) { return model_cpu_start(apic); }
static void mach_model_cpu_stop(uint32_t apic) { model_cpu_stop(apic); }
static void mach_seal_table(void) { ptable_seal(ptable); }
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
void machine_poll(void)
{
    /* the USB devices' descriptors, once, when the journal has had time to
       open at the leader (effects path only: a device is not replayed) */
    static u64 first;
    static int usb_done;
    if (!usb_done) {
        u64 now = obs_rdtsc();
        if (!first) first = now;
        else if (now - first > 30000ull * model_tsc_per_ms()) {
            usb_done = 1;
            usb_scan();
        }
    }
    (void)mach_poll();
}
void machine_serve(const u8 *payload, u32 len) { mach_serve(payload, len); }
void machine_forwarded_done(u32 id) { mach_forget(id); }
void machine_adopt(u32 id, u32 op) { mach_adopt(id, op); }
void machine_internal_answer(u32 op, const u8 *payload, u32 len) { internal_answer(op, payload, len); }
/* the user's work (work.c): what time observed goes to the leader's journal */
void machine_observe(u16 kind, const char *text, u32 n) { obs_note(kind, text, n); }
void machine_condense(void)
{
    if (internal_submit(MOP_CONDENSE, 0, "", 0)) kprintf("JOURNAL kernel=time condense: request queue full\n");
    else kprintf("JOURNAL kernel=time condense asked\n");
}
u64 machine_tsc_per_ms(void) { return model_tsc_per_ms(); }
