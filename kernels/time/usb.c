/* USB on time: the descriptors of the devices on the UHCI controller's root
   ports go into the lead kernel's journal (shared/spec.md section 13a).

   Time reads them once, a while after it starts, on the executor's effects
   path (never during replay). Each device is reset on its port and asked,
   at address 0, for its device descriptor and its product and serial
   strings: the vendor and product numbers go into the journal as a device
   observation, the strings as data, because a device writes them and they
   are not the user's words. Control transfers only; no driver binds. */
#include "kernel.h"
#include "../../shared/machine/virtio-blk.h"

enum { USBCMD = 0, USBSTS = 2, USBINTR = 4, FRNUM = 6, FRBASE = 8, SOFMOD = 12, PORTSC = 16 };
enum { TD_ACTIVE = 1u << 23, TD_STALL = 1u << 22, TD_ERRMASK = 0x7Eu << 16, TD_LS = 1u << 26, TD_CERR = 3u << 27 };
enum { PID_SETUP = 0x2D, PID_IN = 0x69, PID_OUT = 0xE1 };

static inline void outw(u16 port, u16 v) { __asm__ volatile("outw %0, %1" ::"a"(v), "Nd"(port)); }
static inline u16 inw(u16 port)
{
    u16 v;
    __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline void outl(u16 port, u32 v) { __asm__ volatile("outl %0, %1" ::"a"(v), "Nd"(port)); }

static inline u64 rdtsc(void)
{
    u32 lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (u64)hi << 32 | lo;
}
static void sleep_ms(u32 ms)
{
    u64 end = rdtsc() + (u64)ms * machine_tsc_per_ms();
    while (rdtsc() < end) cpu_relax();
}

struct td { volatile u32 link, status, token, buffer; u32 pad[4]; };
struct qh { volatile u32 head, element; u32 pad[2]; };

struct uhci {
    u16 io;
    volatile u32 *frames; /* 1024 entries */
    struct qh *qh;
    struct td *td;        /* 40 descriptors */
    u8 *buf;              /* setup packet at 0, data from 64 */
};

static u32 phys(const volatile void *p) { return (u32)(usize)p; }

/* one control read at address 0: SETUP, IN packets of mps bytes, OUT status;
   the bytes read, or < 0 */
static int control_in(struct uhci *u, int low, u32 mps, u8 type, u8 req, u16 value, u16 index, u16 len)
{
    u8 *s = u->buf;
    s[0] = type; s[1] = req; s[2] = (u8)value; s[3] = (u8)(value >> 8);
    s[4] = (u8)index; s[5] = (u8)(index >> 8); s[6] = (u8)len; s[7] = (u8)(len >> 8);
    u8 *data = u->buf + 64;
    memset(data, 0, 512);
    u32 n = (len + mps - 1) / mps, t = 0;
    if (n + 2 > 40) return -1;
    u32 base = (low ? TD_LS : 0) | TD_CERR | TD_ACTIVE;
    struct td *td = u->td;
    td[t].status = base;
    td[t].token = (7u << 21) | PID_SETUP;
    td[t].buffer = phys(s);
    t++;
    for (u32 i = 0; i < n; i++, t++) {
        u32 l = len - i * mps < mps ? len - i * mps : mps;
        td[t].status = base | (1u << 29); /* short packets are not errors */
        td[t].token = ((l - 1) << 21) | ((i + 1) & 1u) << 19 | PID_IN;
        td[t].buffer = phys(data + i * mps);
    }
    td[t].status = base;
    td[t].token = (0x7FFu << 21) | 1u << 19 | PID_OUT;
    td[t].buffer = 0;
    for (u32 i = 0; i <= t; i++) td[i].link = i < t ? phys(&td[i + 1]) | 4 : 1;
    barrier();
    u->qh->element = phys(&td[0]);
    u64 end = rdtsc() + 200 * machine_tsc_per_ms();
    for (;;) {
        barrier();
        u32 e = u->qh->element;
        if (e & 1) break; /* the queue ran to its end */
        for (u32 i = 0; i <= t; i++)
            if (!(td[i].status & TD_ACTIVE) && (td[i].status & TD_ERRMASK)) {
                u->qh->element = 1;
                return -2;
            }
        /* a short packet stops the queue at the next IN: finish with status */
        u32 got = 0;
        for (u32 i = 1; i < t; i++)
            if (!(td[i].status & TD_ACTIVE) && ((td[i].status + 1) & 0x7FF) < (((td[i].token >> 21) + 1) & 0x7FF)) {
                got = 1;
                break;
            }
        if (got) {
            u->qh->element = 1;
            break;
        }
        if (rdtsc() > end) {
            u->qh->element = 1;
            return -3;
        }
        cpu_relax();
    }
    u32 total = 0;
    for (u32 i = 1; i < t; i++) {
        if (td[i].status & TD_ACTIVE) break;
        total += (td[i].status + 1) & 0x7FF;
    }
    return (int)total;
}

/* a string descriptor as ASCII; its length */
static u32 string(struct uhci *u, int low, u32 mps, u8 index, u16 lang, char *out, u32 cap)
{
    out[0] = 0;
    if (!index) return 0;
    int n = control_in(u, low, mps, 0x80, 6, (u16)(0x300 | index), lang, 2);
    if (n < 2) return 0;
    u8 l = u->buf[64];
    if (l < 2) return 0;
    n = control_in(u, low, mps, 0x80, 6, (u16)(0x300 | index), lang, l);
    if (n < 2) return 0;
    u32 k = 0;
    for (int i = 2; i + 1 < n && k < cap - 1; i += 2) {
        u16 c = (u16)(u->buf[64 + i] | u->buf[64 + i + 1] << 8);
        out[k++] = c >= 0x20 && c < 0x7F ? (char)c : '?';
    }
    out[k] = 0;
    return k;
}

struct text { char b[200]; u32 n; };
static void put(struct text *t, const char *s) { while (*s && t->n < sizeof t->b - 1) t->b[t->n++] = *s++; }
static void put_hex(struct text *t, u32 v, int digits)
{
    for (int i = digits - 1; i >= 0 && t->n < sizeof t->b - 1; i--) t->b[t->n++] = "0123456789abcdef"[(v >> (4 * i)) & 15];
}

static void port_device(struct uhci *u, unsigned port)
{
    u16 reg = (u16)(u->io + PORTSC + 2 * port);
    u16 sc = inw(reg);
    if (!(sc & 1)) return;
    outw(reg, 1u << 9); /* port reset */
    sleep_ms(60);
    outw(reg, 0);
    sleep_ms(10);
    outw(reg, (u16)(1u << 2 | 1u << 1 | 1u << 3)); /* enable; clear the change bits */
    sleep_ms(20);
    sc = inw(reg);
    if (!(sc & 4)) {
        kprintf("USB kernel=time port=%u not enabled sc=%x\n", port, sc);
        return;
    }
    int low = (sc >> 8) & 1;
    u32 mps = 8;
    int n = control_in(u, low, mps, 0x80, 6, 0x100, 0, 8);
    if (n < 8) {
        kprintf("USB kernel=time port=%u device descriptor failed rc=%d\n", port, n);
        return;
    }
    mps = u->buf[64 + 7] >= 8 && u->buf[64 + 7] <= 64 ? u->buf[64 + 7] : 8;
    n = control_in(u, low, mps, 0x80, 6, 0x100, 0, 18);
    if (n < 18) return;
    u8 dd[18];
    memcpy(dd, u->buf + 64, 18);
    u16 vendor = (u16)(dd[8] | dd[9] << 8), product = (u16)(dd[10] | dd[11] << 8);
    u16 lang = 0x409;
    if (control_in(u, low, mps, 0x80, 6, 0x300, 0, 4) >= 4) lang = (u16)(u->buf[66] | u->buf[67] << 8);
    char prod[128], serial[128];
    u32 pl = string(u, low, mps, dd[15], lang, prod, sizeof prod);
    u32 sl = string(u, low, mps, dd[16], lang, serial, sizeof serial);
    kprintf("USB kernel=time port=%u vendor=%x product=%x strings=%u,%u\n", port, vendor, product, pl, sl);
    struct text t = {.n = 0};
    put(&t, "usb port=");
    put_hex(&t, port, 1);
    put(&t, " vendor=");
    put_hex(&t, vendor, 4);
    put(&t, " product=");
    put_hex(&t, product, 4);
    machine_observe(SO_OBS_DEVICE, t.b, t.n);
    t.n = 0;
    put(&t, "usb device strings: product: ");
    put(&t, prod);
    put(&t, "; serial: ");
    put(&t, serial);
    machine_observe(SO_OBS_DATA, t.b, t.n);
}

/* once, from the machinery's poll, a while after time starts */
void usb_scan(void)
{
    const struct so_device *d = 0;
    for (unsigned i = 0; i < ptable->ndevice; i++)
        if (ptable->devices[i].type == SO_DEV_USB_UHCI && ptable->devices[i].owner == SO_KERNEL_TIME)
            d = &ptable->devices[i];
    if (!d || !d->mmio) return;
    struct uhci u;
    u.io = (u16)d->mmio;
    u8 *mem = page_alloc(4);
    if (!mem) return;
    memset(mem, 0, 4 * 4096);
    u.frames = (volatile u32 *)mem;
    u.qh = (struct qh *)(mem + 4096);
    u.td = (struct td *)(mem + 4096 + 64);
    u.buf = mem + 2 * 4096;
    pci_write32(d->port, 4, pci_read32(d->port, 4) | 0x5); /* I/O space, bus master */
    pci_write32(d->port, 0xC0, 0x8F00);                   /* no legacy keyboard emulation */
    outw((u16)(u.io + USBCMD), 4); /* global reset */
    sleep_ms(20);
    outw((u16)(u.io + USBCMD), 0);
    outw((u16)(u.io + USBCMD), 2); /* host controller reset */
    for (int i = 0; i < 100 && (inw((u16)(u.io + USBCMD)) & 2); i++) sleep_ms(1);
    outw((u16)(u.io + USBINTR), 0);
    u.qh->head = 1;
    u.qh->element = 1;
    for (int i = 0; i < 1024; i++) u.frames[i] = phys(u.qh) | 2;
    outl((u16)(u.io + FRBASE), phys(u.frames));
    outw((u16)(u.io + FRNUM), 0);
    outb((u16)(u.io + SOFMOD), 64);
    outw((u16)(u.io + USBSTS), 0xFFFF);
    outw((u16)(u.io + USBCMD), 1 | 1u << 6 | 1u << 7); /* run, configured, 64-byte packets */
    kprintf("USB kernel=time uhci io=%x running\n", u.io);
    for (unsigned p = 0; p < 2; p++) port_device(&u, p);
    outw((u16)(u.io + USBCMD), 0);
    sleep_ms(2);
    page_free(mem);
}
