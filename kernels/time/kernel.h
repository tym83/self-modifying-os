/* time: the deterministic kernel. Shared declarations. */
#ifndef TIME_KERNEL_H
#define TIME_KERNEL_H

#include "../../shared/gen/selfos.h"

/* the name of kernel 2 in console lines: the Makefile's THIRD */
#ifndef SELFOS_THIRD
#define SELFOS_THIRD "relations"
#endif

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;
typedef int64_t i64;
typedef unsigned long usize;

#define SELF_ID ((u8)SO_KERNEL_TIME)
#define TIME_GENERATION 1

/* Partition-private layout of time (inside TIME_BASE..TIME_BASE+TIME_SIZE). */
#define TIME_PT_POOL (SO_TIME_BASE + 0x40000)  /* page-table pages */
#define TIME_PT_POOL_END (SO_TIME_BASE + 0x100000)
#define JOURNAL_BASE 0x08000000ull           /* the journal and its checkpoints, survive restarts */
#define JOURNAL_END 0x0FF00000ull

/* ---- lib.c ---- */
void *memcpy(void *d, const void *s, usize n);
void *memset(void *d, int c, usize n);
int memcmp(const void *a, const void *b, usize n);
void serial_init(u16 port);
void serial_putc(char c);
int serial_getc(void); /* -1 if no byte */
void kprintf(const char *fmt, ...);
u32 crc32c(u32 crc, const void *p, usize n);
void sha256(const void *data, usize n, u8 out[32]);
void hex32(const u8 h[32], char out[65]);
void spin_lock(volatile u32 *l);
void spin_unlock(volatile u32 *l);
__attribute__((noreturn)) void halt_forever(void);
__attribute__((noreturn)) void panic(const char *msg);

static inline void outb(u16 port, u8 v) { __asm__ volatile("outb %0, %1" ::"a"(v), "Nd"(port)); }
static inline u8 inb(u16 port)
{
    u8 v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline u32 inl(u16 port)
{
    u32 v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline void cpu_relax(void) { __asm__ volatile("pause" ::: "memory"); }
static inline void barrier(void) { __asm__ volatile("mfence" ::: "memory"); }
#define READ_ONCE(x) (*(volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, v) (*(volatile __typeof__(x) *)&(x) = (v))

/* ---- arch.c ---- */
void pages_init(void);
void *page_alloc(u32 count);
int page_free(void *p);
void pages_check(void);
void wasm_check(void);
void wasm_work(unsigned operation, u64 now);
void wasm_replay_mode(int replay, u32 hears);
u64 wasm_state_hash(void);
u64 wasm_checkpoint_save(u8 *dst, u64 cap);       /* the modules' state; bytes written */
void wasm_checkpoint_load(const u8 *src, u64 n);
u64 machine_tsc_per_ms(void);

/* the protocol module and the machinery under it (spec section 10) */
struct proto_letter_out { u32 to, len; u8 bytes[SO_LETTER_MAX_PAYLOAD]; };
struct proto_request_out { u32 id, op, arg, arg2, len; u8 bytes[SO_LINEAGE_RECORD_SIZE]; };
extern struct proto_letter_out proto_out[];
extern unsigned proto_nout;
extern struct proto_request_out proto_req[];
extern unsigned proto_nreq;
int protocol_open(const u8 *bytes, u32 length, u64 now);
void protocol_step(u64 now);
void protocol_letter(u32 src, const u8 *p, u32 n);
void protocol_answer(u32 id, const u8 *p, u32 n);
int protocol_running(void);
int protocol_down(void);
void protocol_inject_fault(void);
void protocol_close(void);
void machine_init(const struct so_boot_state *bs);
void machine_check_protocol(void);
int machine_submit(const struct proto_request_out *r);
void machine_poll(void);
void machine_serve(const u8 *payload, u32 len);
void machine_forwarded_done(u32 id);
void machine_adopt(u32 id, u32 op);
void protocol_adopt_dispatched(void);
void machine_internal_answer(u32 op, const u8 *payload, u32 len);
void machine_observe(u16 kind, const char *text, u32 n);
void machine_condense(void);
u64 machine_tsc_per_ms(void);
void usb_scan(void);
void time_send_system(unsigned k, u16 type, const void *p, u32 len);
void time_post_answer(u32 id, const u8 *p, u32 len);
i32 partition_stop(u8 kernel);
i32 partition_start_image(u8 kernel, u32 gen, u64 addr, u64 size);
void paging_make_writable(u64 base, u64 size);

extern const u8 handoff_blob[];
void ho_lapic_enable(void);
u32 ho_lapic_id(void);
void ho_lapic_eoi(void);
void ho_lapic_timer(u32 vector, u32 count, u32 periodic);
u32 ho_lapic_timer_count(void);
i32 ho_send_ipi(u32 apic, u32 vector);
i32 ho_stop_cpus(const struct so_handoff_req *r);
i32 ho_start_partition(const struct so_handoff_req *r);

void arch_cpu_init(void);          /* GDT + IDT for this CPU */
void paging_build(const struct so_ptable *pt, u8 self);
void paging_load(void);
u32 lapic_calibrate(u16 pmport);   /* LAPIC ticks (divide 16) per second */
struct cpu_counters {
    volatile u64 timer;
    volatile u64 letter_ipi;
    volatile u64 wake_ipi;
};
extern struct cpu_counters cpu_ctr[2];
extern volatile u64 heartbeat_step_tick;
int cpu_slot(void);
static inline void irq_on(void) { __asm__ volatile("sti" ::: "memory"); }
static inline void irq_off(void) { __asm__ volatile("cli" ::: "memory"); }
static inline void wait_irq(void) { __asm__ volatile("sti; hlt; cli" ::: "memory"); }

/* ---- letters.c ---- */
struct ring {
    volatile struct so_ring_header *h;
    volatile u8 *data;
    volatile struct so_ring_consumer *c;
    u8 src, dst;
};
enum { RX_EMPTY = 0, RX_OK, RX_CORRUPT, RX_RESYNC };
struct rx {
    struct so_letter hdr;
    u8 payload[SO_LETTER_MAX_PAYLOAD];
    u32 reason; /* RX_CORRUPT: CORRUPT_* */
    u64 lost;   /* letters skipped at resync */
};
void ring_open(struct ring *r, u8 src, u8 dst);
void ring_sender_init(struct ring *r);
int ring_send(struct ring *r, u8 kind, u16 type, const void *payload, u32 len, u32 gen);
int ring_sender_reset_poll(struct ring *r);
int ring_recv(struct ring *r, struct rx *out);
int ring_next_is_data(struct ring *r);
u32 letter_crc(const struct so_letter *h, const void *payload);
int ring_space_notice(struct ring *r);
int ring_space_seen(struct ring *r, u32 *last);

/* ---- journal.c ---- */
void executor_main(const struct so_bootinfo *bi, int cold);
void recorder_main(void);

/* ---- boot.c ---- */
extern struct so_ptable *ptable;
extern int uefi_boot;
extern struct so_boot_state boot_state;
extern u32 lapic_ticks_per_s;
u16 boot_pm_port(void);
void user_line(const char *line); /* work.c */
void ptable_seal(struct so_ptable *pt);
int ptable_check(const struct so_ptable *pt);
const struct so_image *image_find(const struct so_ptable *pt, u8 kernel, u32 gen);
i32 partition_restart(u8 kernel, u32 gen, u32 reason);

#endif
