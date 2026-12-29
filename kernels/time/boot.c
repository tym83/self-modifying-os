/*
 * time: cold boot from Limine (multiboot2), ACPI MADT, the partition table,
 * the image store, and starting the other kernels through the handoff code.
 */
#include "kernel.h"
#include "../../shared/machine/virtio-blk.h"

struct so_ptable *ptable = (struct so_ptable *)SO_PTABLE_ADDR;
u32 lapic_ticks_per_s;
static u16 pm_port;
extern char _start[];

struct module {
    u64 start, end;
    const char *str;
};

/* Booted by the UEFI loader (section 8): the disk state it acted on. */
int uefi_boot;
struct so_boot_state boot_state;

/* ---- partition table ---- */
void ptable_seal(struct so_ptable *pt)
{
    pt->change++;
    pt->crc = 0;
    pt->crc = crc32c(0, pt, sizeof *pt);
}

static int overlap(u64 a, u64 an, u64 b, u64 bn) { return a < b + bn && b < a + an; }

/* The overlap check of shared/spec.md section 1. Returns 0 when the table is sound. */
int ptable_check(const struct so_ptable *pt)
{
    for (unsigned i = 0; i < pt->npart; i++) {
        const struct so_partition *a = &pt->parts[i];
        if (a->ncpus == 0 || a->ncpus > SO_PART_MAX_CPUS || a->base + a->size > pt->mem_total)
            return 1;
        for (unsigned j = i + 1; j < pt->npart; j++) {
            const struct so_partition *b = &pt->parts[j];
            if (overlap(a->base, a->size, b->base, b->size))
                return 2;
            for (unsigned x = 0; x < a->ncpus; x++)
                for (unsigned y = 0; y < b->ncpus; y++)
                    if (a->apic_ids[x] == b->apic_ids[y])
                        return 3;
            if (a->com_port == b->com_port)
                return 4;
        }
        for (unsigned r = 0; r < pt->nregion; r++)
            if (overlap(a->base, a->size, pt->regions[r].base, pt->regions[r].size))
                return 5;
    }
    for (unsigned r = 0; r < pt->nregion; r++)
        for (unsigned s = r + 1; s < pt->nregion; s++)
            if (overlap(pt->regions[r].base, pt->regions[r].size, pt->regions[s].base, pt->regions[s].size))
                return 6;
    for (unsigned d = 0; d < pt->ndevice; d++)
        for (unsigned e = d + 1; e < pt->ndevice; e++)
            if (pt->devices[d].type == pt->devices[e].type && pt->devices[d].port == pt->devices[e].port &&
                pt->devices[d].mmio == pt->devices[e].mmio)
                return 7;
    return 0;
}

const struct so_image *image_find(const struct so_ptable *pt, u8 kernel, u32 gen)
{
    for (unsigned i = 0; i < pt->nimage; i++)
        if (pt->images[i].kernel == kernel && pt->images[i].generation == gen)
            return &pt->images[i];
    return 0;
}

static void fill_req(struct so_handoff_req *q, u8 kernel, u32 gen, u32 reason)
{
    const struct so_partition *p = &ptable->parts[kernel];
    memset(q, 0, sizeof *q);
    q->kernel = kernel;
    q->part_base = p->base;
    q->part_size = p->size;
    q->tramp_page = SO_TRAMP_BASE + 0x1000ull * kernel;
    q->park_page = SO_PARK_PAGE;
    q->scratch = SO_TIME_BASE + SO_PART_SCRATCH_OFFSET;
    q->pmtimer_port = pm_port;
    q->bsp_apic = ptable->bsp_apic;
    q->ncpus = p->ncpus;
    q->generation = gen;
    q->reason = reason;
    q->starter = SELF_ID;
    for (unsigned i = 0; i < p->ncpus; i++)
        q->apic_ids[i] = p->apic_ids[i];
    q->ptable = SO_PTABLE_ADDR;
}

/* Stop a partition and start it again from the image store. Leader only. */
i32 partition_restart(u8 kernel, u32 gen, u32 reason)
{
    const struct so_image *im = image_find(ptable, kernel, gen);
    if (!im)
        return -10;
    struct so_handoff_req q;
    fill_req(&q, kernel, gen, reason);
    q.image_addr = im->base;
    q.image_size = im->size;
    struct so_partition *p = &ptable->parts[kernel];
    p->state = SO_PART_STOPPED;
    ptable_seal(ptable);
    i32 rc = ho_stop_cpus(&q);
    if (rc < 0)
        return rc;
    rc = ho_start_partition(&q);
    if (rc == (i32)p->ncpus) {
        p->state = SO_PART_RUNNING;
        p->generation = gen;
        p->boots++;
        ptable_seal(ptable);
    }
    return rc;
}

/* Stop a running partition with INIT (slot_stop). Leader only. */
i32 partition_stop(u8 kernel)
{
    struct so_partition *p = &ptable->parts[kernel];
    if (p->state != SO_PART_RUNNING)
        return 0;
    struct so_handoff_req q;
    fill_req(&q, kernel, p->generation, SO_BOOT_BY_LEADER);
    p->state = SO_PART_STOPPED;
    ptable_seal(ptable);
    return ho_stop_cpus(&q);
}

/* Start an image that the lineage owner checked (slot_start). */
i32 partition_start_image(u8 kernel, u32 gen, u64 addr, u64 size)
{
    struct so_partition *p = &ptable->parts[kernel];
    struct so_handoff_req q;
    fill_req(&q, kernel, gen, SO_BOOT_BY_LEADER);
    q.image_addr = addr;
    q.image_size = size;
    if (p->state == SO_PART_RUNNING) {
        p->state = SO_PART_STOPPED;
        ptable_seal(ptable);
        i32 rc = ho_stop_cpus(&q);
        if (rc < 0)
            return rc;
    }
    i32 rc = ho_start_partition(&q);
    if (rc == (i32)p->ncpus) {
        p->state = SO_PART_RUNNING;
        p->generation = gen;
        p->boots++;
        ptable_seal(ptable);
    }
    return rc;
}

/* ---- ACPI ---- */
struct acpi_hdr {
    char sig[4];
    u32 len;
    u8 rev, sum;
    char oem[6], table[8];
    u32 oemrev, creator, creatorrev;
} __attribute__((packed));

static const struct acpi_hdr *acpi_find(const u8 *rsdp, const char *sig)
{
    u32 rsdt = *(const u32 *)(rsdp + 16);
    u64 xsdt = rsdp[15] >= 2 ? *(const u64 *)(rsdp + 24) : 0;
    const struct acpi_hdr *root = (const void *)(xsdt ? xsdt : (u64)rsdt);
    unsigned w = xsdt ? 8 : 4;
    unsigned n = (root->len - sizeof *root) / w;
    const u8 *ents = (const u8 *)root + sizeof *root;
    for (unsigned i = 0; i < n; i++) {
        u64 a = w == 8 ? *(const u64 *)(ents + 8 * i) : *(const u32 *)(ents + 4 * i);
        const struct acpi_hdr *h = (const void *)a;
        if (!memcmp(h->sig, sig, 4))
            return h;
    }
    return 0;
}

/* ---- cold boot ---- */
static u64 align_up(u64 v, u64 a) { return (v + a - 1) & ~(a - 1); }

static int str_eq_prefix(const char *s, const char *p)
{
    while (*p)
        if (*s++ != *p++)
            return 0;
    return 1;
}

static u32 parse_uint(const char *s)
{
    u32 v = 0;
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (u32)(*s++ - '0');
    return v;
}

static void add_region(struct so_ptable *pt, u32 type, u8 writer, u8 readers, u8 src, u8 dst, u64 base, u64 size)
{
    struct so_region *r = &pt->regions[pt->nregion++];
    r->type = type;
    r->writer = writer;
    r->readers = readers;
    r->src = src;
    r->dst = dst;
    r->base = base;
    r->size = size;
}

static void print_cpus(const struct so_partition *p, char *out)
{
    int n = 0;
    for (unsigned i = 0; i < p->ncpus; i++) {
        if (i)
            out[n++] = ',';
        u32 v = p->apic_ids[i];
        if (v >= 10)
            out[n++] = (char)('0' + v / 10);
        out[n++] = (char)('0' + v % 10);
    }
    out[n] = 0;
}

static i32 start_partition(u8 kernel, u32 gen)
{
    const struct so_image *im = image_find(ptable, kernel, gen);
    if (!im)
        return -10;
    struct so_handoff_req q;
    fill_req(&q, kernel, gen, SO_BOOT_BY_LEADER);
    q.image_addr = im->base;
    q.image_size = im->size;
    i32 rc = ho_start_partition(&q);
    struct so_partition *p = &ptable->parts[kernel];
    if (rc == (i32)p->ncpus) {
        p->state = SO_PART_RUNNING;
        p->generation = gen;
        p->boots++;
        ptable_seal(ptable);
    }
    char cpus[32];
    print_cpus(p, cpus);
    kprintf("START kernel=%s gen=%u cpus=%s rc=%d\n", kernel == SO_KERNEL_GRAPH ? "graph" : "graph-b", gen, cpus, rc);
    return rc;
}

static void time_cold_continue(const struct so_bootinfo *bi);
extern u64 on_stack(void *top, u64 (*fn)(void *), void *arg);
static u8 cold_cpu_stack[65536] __attribute__((aligned(16)));
static u64 cold_continue_thunk(void *bi)
{
    time_cold_continue(bi);
    return 0;
}

void time_cold_main(u32 magic, u64 mbi)
{
    serial_init((u16)SO_COM_TIME);
    /* The firmware leaves the legacy 8259 PICs routing the PIT to vector 8 on
       this CPU. Every kernel uses its local APIC only, so mask both PICs. */
    outb(0x21, 0xFF);
    outb(0xA1, 0xFF);
    kprintf("time: cold boot, multiboot2 magic=%x\n", magic);
    if (magic != 0x36d76289)
        panic("not booted by a multiboot2 loader");

    struct module mods[8];
    unsigned nmod = 0;
    const u8 *rsdp = 0;
    u64 mem_top = 0;
    int model_clash = 0;
    u64 model_ram = SO_MODEL_BASE; /* the end of the RAM that covers the slot's region */
    for (u64 t = mbi + 8;;) {
        u32 type = *(u32 *)t, size = *(u32 *)(t + 4);
        if (type == 0)
            break;
        if (type == 3 && nmod < 8) {
            mods[nmod].start = *(u32 *)(t + 8);
            mods[nmod].end = *(u32 *)(t + 12);
            mods[nmod].str = (const char *)(t + 16);
            nmod++;
        } else if (type == 6) {
            u32 esz = *(u32 *)(t + 8);
            for (u64 e = t + 16; e < t + size; e += esz) {
                u64 base = *(u64 *)e, len = *(u64 *)(e + 8);
                u32 et = *(u32 *)(e + 16);
                /* every range the kernels own must be RAM the firmware gave up */
                if (et != 1 && base < SO_BUILD_BASE + 3 * SO_BUILD_STRIDE && base + len > SO_TRAMP_BASE &&
                    base >= 0x100000)
                    kprintf("MEMORY reserved %lx-%lx type=%u\n", base, base + len, et);
                if (et == 1 && base + len > mem_top && base < 0x100000000ull)
                    mem_top = base + len;
                if (et != 1 && ((base < SO_MODEL_BASE + SO_MODEL_SIZE && base + len > SO_MODEL_BASE) ||
                                (base < SO_MODEL_SCRATCH_BASE + SO_MODEL_SCRATCH_SIZE &&
                                 base + len > SO_MODEL_SCRATCH_BASE))) {
                    model_clash = 1;
                    kprintf("MEMORY reserved %lx-%lx type=%u inside the model slot\n", base, base + len, et);
                }
                /* the slot's region lies above 4 GiB: RAM must cover it
                   without a gap (the map lists its ranges in order) */
                if (et == 1 && base <= model_ram && base + len > model_ram)
                    model_ram = base + len;
            }
        } else if (type == 14 || type == 15) {
            rsdp = (const u8 *)(t + 8);
        }
        t = align_up(t + size, 8);
    }
    if (!rsdp)
        panic("no ACPI RSDP from the loader");

    const struct acpi_hdr *madt = acpi_find(rsdp, "APIC");
    const struct acpi_hdr *fadt = acpi_find(rsdp, "FACP");
    if (!madt || !fadt)
        panic("no MADT or FADT");
    u32 lapic_addr = *(const u32 *)((const u8 *)madt + 36);
    u8 apics[16];
    unsigned napic = 0;
    for (const u8 *e = (const u8 *)madt + 44; e < (const u8 *)madt + madt->len; e += e[1]) {
        if (e[0] == 0 && (*(const u32 *)(e + 4) & 1) && napic < 16)
            apics[napic++] = e[3];
        if (e[1] == 0)
            break;
    }
    pm_port = (u16) * (const u32 *)((const u8 *)fadt + 76);
    kprintf("time: MADT lapic=%x cpus=%u pmtimer=%x mem_top=%lx modules=%u\n", lapic_addr, napic, pm_port, mem_top,
            nmod);
    /* On the UEFI path the bootstrap CPU is never in a partition (section 8). */
    unsigned first_cpu = 0;
    for (unsigned i = 0; i < nmod; i++)
        if (str_eq_prefix(mods[i].str, "lead "))
            first_cpu = 1;
    if (napic < 6 + first_cpu)
        panic("need 6 CPUs besides the bootstrap CPU");

    /* Image store: copy the loader's modules out before anything else is written. */
    struct so_ptable pt;
    memset(&pt, 0, sizeof pt);
    u64 next = SO_IMAGES_BASE;
    for (unsigned i = 0; i < nmod; i++) {
        const char *s = mods[i].str;
        u64 len = mods[i].end - mods[i].start;
        if (str_eq_prefix(s, "lead ")) {
            if (len < sizeof boot_state)
                panic("lead module too short");
            memcpy(&boot_state, (const void *)mods[i].start, sizeof boot_state);
            uefi_boot = 1;
            continue;
        }
        if (str_eq_prefix(s, "protocol")) {
            if (next + len > SO_IMAGES_BASE + SO_IMAGES_SIZE)
                panic("image store full");
            memcpy((void *)next, (const void *)mods[i].start, len);
            struct so_image *im = &pt.images[pt.nimage++];
            im->kernel = (u8)SO_IMAGE_PROTOCOL;
            im->generation = 1;
            im->base = next;
            im->size = len;
            im->crc = crc32c(0, (const void *)next, len);
            kprintf("IMAGE protocol base=%lx size=%lu crc=%x\n", next, len, im->crc);
            next = align_up(next + len, 4096);
            continue;
        }
        if (!str_eq_prefix(s, "image "))
            continue;
        s += 6;
        u8 k;
        if (str_eq_prefix(s, "time "))
            k = SO_KERNEL_TIME;
        else if (str_eq_prefix(s, "graph "))
            k = SO_KERNEL_GRAPH;
        else if (str_eq_prefix(s, "graphb "))
            k = SO_KERNEL_TABLE; /* the interim third kernel, spec section 13 */
        else
            panic("unknown kernel in an image module string");
        while (*s && *s != ' ')
            s++;
        u32 gen = parse_uint(s + 1);
        if (overlap(mods[i].start, len, SO_SHARED_BASE, SO_SHARED_SIZE) ||
            overlap(mods[i].start, len, SO_IMAGES_BASE, SO_IMAGES_SIZE))
            panic("loader placed a module inside the shared region or the image store");
        if (next + len > SO_IMAGES_BASE + SO_IMAGES_SIZE)
            panic("image store full");
        memcpy((void *)next, (const void *)mods[i].start, len);
        struct so_image *im = &pt.images[pt.nimage++];
        im->kernel = k;
        im->generation = gen;
        im->base = next;
        im->size = len;
        im->crc = crc32c(0, (const void *)next, len);
        kprintf("IMAGE kernel=%u gen=%u base=%lx size=%lu crc=%x\n", k, gen, next, len, im->crc);
        next = align_up(next + len, 4096);
    }

    /* Partition table. */
    memset((void *)SO_SHARED_BASE, 0, SO_SHARED_SIZE);
    pt.magic = SO_PTABLE_MAGIC;
    pt.spec_version = SO_SPEC_VERSION;
    pt.leader = uefi_boot ? (u8)boot_state.leader : SO_KERNEL_TIME;
    pt.successor = uefi_boot ? (u8)boot_state.standby : SO_KERNEL_GRAPH;
    pt.bsp_apic = (u8)ho_lapic_id();
    pt.lapic_base = lapic_addr;
    pt.mem_total = mem_top;
    pt.npart = 3;
    static const u64 bases[3] = {SO_TIME_BASE, SO_GRAPH_BASE, SO_TABLE_BASE};
    static const u64 sizes[3] = {SO_TIME_SIZE, SO_GRAPH_SIZE, SO_TABLE_SIZE};
    static const u16 coms[3] = {SO_COM_TIME, SO_COM_GRAPH, SO_COM_TABLE};
    static const u16 irqs[3] = {4, 3, 4};
    for (u8 k = 0; k < 3; k++) {
        struct so_partition *p = &pt.parts[k];
        p->kernel = k;
        p->state = k == SO_KERNEL_TIME ? SO_PART_RUNNING : SO_PART_EMPTY;
        for (unsigned i = 0; i < pt.nimage; i++)
            if (k != SO_KERNEL_TIME && pt.images[i].kernel == k)
                p->state = SO_PART_STOPPED;
        p->ncpus = 2;
        p->apic_ids[0] = apics[first_cpu + 2 * k];
        p->apic_ids[1] = apics[first_cpu + 2 * k + 1];
        /* letters wake the CPU that drains the rings: the recorder in time, the first CPU elsewhere */
        p->wake_apic = k == SO_KERNEL_TIME ? p->apic_ids[1] : p->apic_ids[0];
        if (uefi_boot && k != SO_KERNEL_TIME)
            p->generation = boot_state.generation[k];
        p->generation = k == SO_KERNEL_TIME ? TIME_GENERATION : 0;
        p->boots = k == SO_KERNEL_TIME ? 1 : 0;
        p->base = bases[k];
        p->size = sizes[k];
        p->com_port = coms[k];
        p->com_irq = irqs[k];
    }
    if (!uefi_boot && pt.parts[0].apic_ids[0] != pt.bsp_apic)
        panic("time must run on the bootstrap CPU");
    add_region(&pt, SO_REGION_PTABLE, SO_KERNEL_ALL, 7, 0, 0, SO_PTABLE_ADDR, 0x1000);
    for (u8 k = 0; k < 3; k++)
        add_region(&pt, SO_REGION_STATUS, k, 7, k, k, SO_STATUS_BASE + 0x1000ull * k, 0x1000);
    for (u8 s = 0; s < 3; s++)
        for (u8 d = 0; d < 3; d++) {
            if (s == d)
                continue;
            u64 ra = SO_RING_BASE + (s * 3ull + d) * SO_RING_STRIDE;
            add_region(&pt, SO_REGION_RING_PRODUCER, s, (u8)(1u << d), s, d, ra, SO_RING_CONS_OFFSET);
            add_region(&pt, SO_REGION_RING_CONSUMER, d, (u8)(1u << s), s, d, ra + SO_RING_CONS_OFFSET, 0x1000);
        }
    for (u8 k = 0; k < 3; k++)
        add_region(&pt, SO_REGION_CONTEXT, k, 7, k, k,
                   SO_CONTEXT_BASE + k * 2ull * SO_SNAPSHOT_SLOT_SIZE, 2ull * SO_SNAPSHOT_SLOT_SIZE);
    add_region(&pt, SO_REGION_IMAGES, SO_KERNEL_NONE, 7, 0, 0, SO_IMAGES_BASE, SO_IMAGES_SIZE);
    add_region(&pt, SO_REGION_LOWPAGES, SO_KERNEL_NONE, 0, 0, 0, SO_TRAMP_BASE, SO_PARK_PAGE + 0x1000 - SO_TRAMP_BASE);
    add_region(&pt, SO_REGION_LAPIC, SO_KERNEL_ALL, 7, 0, 0, lapic_addr, 0x1000);
    for (u8 k = 0; k < 3; k++) {
        struct so_device *d = &pt.devices[pt.ndevice++];
        d->type = SO_DEV_UART16550;
        d->owner = k;
        d->port = coms[k];
    }
    struct so_device *pm = &pt.devices[pt.ndevice++];
    pm->type = SO_DEV_PMTIMER;
    pm->owner = SO_KERNEL_ALL;
    pm->port = pm_port;
    if (uefi_boot) {
        /* the ACPI reset register (FADT RESET_REG at 116, RESET_VALUE at 128) */
        const u8 *f = (const u8 *)fadt;
        if (fadt->len >= 129 && f[116] == 1) {
            struct so_device *rd = &pt.devices[pt.ndevice++];
            rd->type = SO_DEV_RESET;
            rd->owner = pt.leader;
            rd->port = (u16) * (const u64 *)(f + 120);
            rd->mmio = f[128];
            kprintf("RESET register port=%x value=%x\n", rd->port, (u32)rd->mmio);
        }
        /* the lineage disk: owned by the leader, its registers mapped by it alone */
        int bdf = vblk_find();
        if (bdf >= 0) {
            struct vblk v;
            if (vblk_probe(&v, (u16)bdf))
                panic("lineage disk without virtio 1.0 capabilities");
            struct so_device *vd = &pt.devices[pt.ndevice++];
            vd->type = SO_DEV_VIRTIO_BLK;
            vd->owner = pt.leader;
            vd->port = (u16)bdf;
            vd->mmio = v.region_base;
            /* every kernel maps the registers read-only; the owner alone writes them */
            add_region(&pt, SO_REGION_DEVICE, pt.leader, 7, 0, 0, v.region_base, v.region_size);
            kprintf("DISK virtio-blk bdf=%x registers=%lx+%lx owner=%u\n", bdf, v.region_base, v.region_size,
                    pt.leader);
        }
        for (u8 k = 0; k < 3; k++)
            add_region(&pt, SO_REGION_BUILD, k, (u8)(1u << k), k, k, SO_BUILD_BASE + k * SO_BUILD_STRIDE,
                       SO_BUILD_STRIDE);
        /* the model disks (docs/models.md): one per kernel at PCI devices
           0x10, 0x11 and 0x12, each owned by its kernel; with them, the
           model slot: the region above the shared regions and the CPU after
           the kernels' six, free until the disk owner gives it to a round */
        unsigned nmodel = 0;
        for (u8 k = 0; k < 3; k++) {
            u16 mbdf = (u16)((0x10 + k) << 3);
            u32 id = pci_read32(mbdf, 0);
            struct vblk mv;
            if ((id & 0xFFFF) != VIRTIO_VENDOR || id >> 16 != VIRTIO_BLK_MODERN || vblk_probe(&mv, mbdf))
                continue;
            if (pt.ndevice >= sizeof pt.devices / sizeof pt.devices[0]) {
                kprintf("DISK model kernel=%u bdf=%x: the partition table has no room for it\n", k, mbdf);
                continue;
            }
            struct so_device *md = &pt.devices[pt.ndevice++];
            md->type = SO_DEV_MODEL_DISK;
            md->owner = k;
            md->port = mbdf;
            md->mmio = mv.region_base;
            add_region(&pt, SO_REGION_DEVICE, k, (u8)(1u << k), 0, 0, mv.region_base, mv.region_size);
            kprintf("DISK model kernel=%u bdf=%x registers=%lx+%lx\n", k, mbdf, mv.region_base, mv.region_size);
            nmodel++;
        }
        /* the first UHCI controller on bus 0: time reads its devices'
           descriptors into the journal (kernels/time/usb.c) */
        for (u16 dev = 0; dev < 32; dev++) {
            u16 ubdf = (u16)(dev << 3);
            if ((pci_read32(ubdf, 0) & 0xFFFF) == 0xFFFF || pci_read32(ubdf, 8) >> 8 != 0x0C0300) continue;
            if (pt.ndevice >= sizeof pt.devices / sizeof pt.devices[0]) break;
            struct so_device *ud = &pt.devices[pt.ndevice++];
            ud->type = SO_DEV_USB_UHCI;
            ud->owner = SO_KERNEL_TIME;
            ud->port = ubdf;
            ud->mmio = pci_read32(ubdf, 0x20) & 0xFFE0;
            kprintf("USB uhci bdf=%x io=%lx owner=time\n", ubdf, ud->mmio);
            break;
        }
        if (nmodel == 3 && napic > first_cpu + 6 && model_ram >= SO_MODEL_BASE + SO_MODEL_SIZE &&
            mem_top >= SO_MODEL_SCRATCH_BASE + SO_MODEL_SCRATCH_SIZE && !model_clash) {
            add_region(&pt, SO_REGION_MODEL, SO_KERNEL_NONE, 0, apics[first_cpu + 6], 0, SO_MODEL_BASE, SO_MODEL_SIZE);
            kprintf("MODEL slot memory=%lx-%lx cpu=%u free\n", SO_MODEL_BASE, SO_MODEL_BASE + SO_MODEL_SIZE,
                    apics[first_cpu + 6]);
        }
    }
    /* the partition table page is written by the leader only */
    pt.regions[0].writer = SO_KERNEL_TIME;
    int bad = ptable_check(&pt);
    if (bad) {
        kprintf("PTABLE overlap check failed code=%d\n", bad);
        panic("partition table rejected");
    }
    memcpy(ptable, &pt, sizeof pt);
    ptable_seal(ptable);
    kprintf("PTABLE ok change=%lu leader=%u successor=%u regions=%u images=%u\n", ptable->change,
            ptable->leader, ptable->successor, ptable->nregion, ptable->nimage);

    if (uefi_boot) {
        /* start this kernel's own first CPU, then park the bootstrap CPU */
        ho_lapic_enable();
        struct so_handoff_req q;
        fill_req(&q, SO_KERNEL_TIME, TIME_GENERATION, SO_BOOT_COLD);
        q.flags = SO_HANDOFF_F_NO_COPY;
        q.entry = (u64)_start;
        q.ncpus = 1;
        q.apic_ids[0] = ptable->parts[SELF_ID].apic_ids[0];
        q.scratch = SO_TIME_BASE + SO_PART_SCRATCH_OFFSET;
        kprintf("BSP hands time to cpu=%u and parks\n", q.apic_ids[0]);
        i32 rc = ho_start_partition(&q);
        if (rc != 1)
            panic("time's first CPU did not start");
        for (;;)
            __asm__ volatile("cli; hlt");
    }
    time_cold_continue(0);
}

/* The rest of the cold boot, on time's first CPU. */
static void time_cold_continue(const struct so_bootinfo *bi)
{
    (void)bi;
    volatile struct so_status *st = (void *)(SO_STATUS_BASE + 0x1000ull * SELF_ID);
    st->magic = SO_STATUS_MAGIC;
    st->kernel = SELF_ID;
    st->generation = TIME_GENERATION;
    st->state = SO_STATE_BOOTING;

    arch_cpu_init();
    paging_build(ptable, SELF_ID);
    paging_load();
    ho_lapic_enable();

    char cpus[32];
    print_cpus(&ptable->parts[SELF_ID], cpus);
    kprintf("BOOT kernel=time gen=%u cpus=%s mem=%lx-%lx reason=cold\n", TIME_GENERATION, cpus,
            ptable->parts[SELF_ID].base, ptable->parts[SELF_ID].base + ptable->parts[SELF_ID].size);

    executor_main(0, 1);
}

/* Starts time's second CPU (the recorder) and the other two kernels. */
void boot_start_others(void)
{
    struct so_handoff_req q;
    fill_req(&q, SO_KERNEL_TIME, TIME_GENERATION, SO_BOOT_OWN_AP);
    q.flags = SO_HANDOFF_F_NO_COPY;
    q.entry = (u64)_start;
    q.ncpus = 1;
    q.apic_ids[0] = ptable->parts[SELF_ID].apic_ids[1];
    i32 rc = ho_start_partition(&q);
    kprintf("START kernel=time cpu=%u role=recorder rc=%d\n", q.apic_ids[0], rc);
    if (rc != 1)
        panic("recorder CPU did not start");
    /* each kernel starts with its lowest loaded generation: the ISO carries
       graph's generations 1 and 2 (the second for the restart test), the
       UEFI loader exactly the generation the slot cells select. The third
       partition runs the interim graph-b when an image for it was loaded
       (spec section 13), otherwise it stays empty. */
    for (u8 k = SO_KERNEL_GRAPH; k <= SO_KERNEL_TABLE; k++) {
        const struct so_image *first = 0;
        for (unsigned i = 0; i < ptable->nimage; i++)
            if (ptable->images[i].kernel == k && (!first || ptable->images[i].generation < first->generation))
                first = &ptable->images[i];
        if (first)
            start_partition(k, first->generation);
        else if (k == SO_KERNEL_TABLE)
            kprintf("EMPTY kernel=table cpus=%u,%u reserved for the third kernel\n",
                    ptable->parts[SO_KERNEL_TABLE].apic_ids[0], ptable->parts[SO_KERNEL_TABLE].apic_ids[1]);
    }
}

static volatile u32 recorder_go;

void boot_release_recorder(void) { WRITE_ONCE(recorder_go, 1); }

/* ---- the model CPU (shared/machine/models.h) ---- */
extern struct model_job time_model_job;
void model_cpu_main(struct model_job *job) __attribute__((noreturn));
static u8 model_cpu_stack[262144] __attribute__((aligned(16)));
static u64 model_cpu_thunk(void *job)
{
    model_cpu_main(job);
}
static void model_req(struct so_handoff_req *q, u32 apic)
{
    fill_req(q, SO_KERNEL_TIME, TIME_GENERATION, SO_BOOT_OWN_AP);
    q->flags = SO_HANDOFF_F_NO_COPY;
    q->entry = (u64)_start;
    q->part_base = SO_MODEL_SCRATCH_BASE; /* the handoff's scratch, below 4 GiB */
    q->part_size = SO_MODEL_SCRATCH_SIZE;
    q->ncpus = 1;
    q->apic_ids[0] = apic;
}
i32 model_cpu_start(u32 apic)
{
    struct so_handoff_req q;
    model_req(&q, apic);
    return ho_start_partition(&q);
}
void model_cpu_stop(u32 apic)
{
    struct so_handoff_req q;
    model_req(&q, apic);
    ho_stop_cpus(&q);
}

/* ELF entry (through the handoff trampoline). */
void time_entry(const struct so_bootinfo *bi, u64 slot, u64 apic)
{
    ptable = (struct so_ptable *)bi->ptable;
    if (bi->part_base == SO_MODEL_SCRATCH_BASE) {
        /* the model CPU: own stack in the kernel image, time's page tables */
        arch_cpu_init();
        paging_load();
        on_stack(model_cpu_stack + sizeof model_cpu_stack, model_cpu_thunk, &time_model_job);
    }
    if (slot >= 2) /* a model CPU started as part of a whole-partition restart: it has no role */
        for (;;) __asm__ volatile("cli; hlt");
    if (bi->reason == SO_BOOT_OWN_AP) {
        while (!READ_ONCE(recorder_go)) cpu_relax();
        arch_cpu_init();
        paging_load();
        ho_lapic_enable();
        recorder_main();
    }
    if (bi->reason == SO_BOOT_COLD) {
        pm_port = 0;
        for (unsigned i = 0; i < ptable->ndevice; i++)
            if (ptable->devices[i].type == SO_DEV_PMTIMER)
                pm_port = ptable->devices[i].port;
        /* the handoff scratch stack is reused when this CPU starts the
           recorder, so the cold boot continues on a stack of its own */
        on_stack(cold_cpu_stack + sizeof cold_cpu_stack, cold_continue_thunk, (void *)bi);
    }
    if (apic == ptable->parts[SELF_ID].apic_ids[0]) {
        serial_init((u16)SO_COM_TIME);
        pm_port = 0;
        for (unsigned i = 0; i < ptable->ndevice; i++)
            if (ptable->devices[i].type == SO_DEV_PMTIMER)
                pm_port = ptable->devices[i].port;
        arch_cpu_init();
        paging_build(ptable, SELF_ID);
        paging_load();
        ho_lapic_enable();
        char cpus[32];
        print_cpus(&ptable->parts[SELF_ID], cpus);
        kprintf("BOOT kernel=time gen=%u cpus=%s mem=%lx-%lx reason=%s starter=%u\n", bi->generation, cpus,
                bi->part_base, bi->part_base + bi->part_size,
                bi->reason == SO_BOOT_BY_SUCCESSOR ? "restart-by-successor" : "restart-by-leader", bi->starter);
        executor_main(bi, 0);
    }
    while (!READ_ONCE(recorder_go))
        cpu_relax();
    arch_cpu_init();
    paging_load();
    ho_lapic_enable();
    recorder_main();
}

u16 boot_pm_port(void) { return pm_port; }
