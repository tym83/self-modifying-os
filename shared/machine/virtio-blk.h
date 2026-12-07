/* A polling virtio-blk driver for the lineage disk (shared/spec.md section 9):
   virtio 1.0, modern PCI transport only, one virtqueue, no interrupts.
   Header-only and freestanding; the caller provides identity-mapped memory
   for the queue (VBLK_QUEUE_BYTES, page aligned) and for request buffers.
   Specification: Virtual I/O Device (VIRTIO) Version 1.0, sections 2.4,
   4.1.4 and 5.2. */
#ifndef SELFOS_VIRTIO_BLK_H
#define SELFOS_VIRTIO_BLK_H
#include <stdint.h>

#define VBLK_QSIZE 16u
#define VBLK_QUEUE_BYTES 0x3000u
#define VIRTIO_VENDOR 0x1AF4u
#define VIRTIO_BLK_MODERN 0x1042u

static inline void vblk_outl(uint16_t port, uint32_t v) { __asm__ volatile("outl %0, %1" ::"a"(v), "Nd"(port)); }
static inline uint32_t vblk_inl(uint16_t port)
{
    uint32_t v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static __attribute__((unused)) uint32_t pci_read32(uint16_t bdf, uint8_t off)
{
    vblk_outl(0xCF8, 0x80000000u | (uint32_t)bdf << 8 | (off & 0xFCu));
    return vblk_inl(0xCFC);
}
static __attribute__((unused)) void pci_write32(uint16_t bdf, uint8_t off, uint32_t v)
{
    vblk_outl(0xCF8, 0x80000000u | (uint32_t)bdf << 8 | (off & 0xFCu));
    vblk_outl(0xCFC, v);
}

/* The bus/device/function of the first modern virtio-blk device on bus 0, or -1. */
static __attribute__((unused)) int vblk_find(void)
{
    for (uint16_t dev = 0; dev < 32; dev++) {
        uint16_t bdf = (uint16_t)(dev << 3);
        uint32_t id = pci_read32(bdf, 0);
        if ((id & 0xFFFF) == VIRTIO_VENDOR && id >> 16 == VIRTIO_BLK_MODERN)
            return bdf;
    }
    return -1;
}

static __attribute__((unused)) uint64_t vblk_bar_base(uint16_t bdf, uint8_t bar)
{
    uint32_t lo = pci_read32(bdf, (uint8_t)(0x10 + 4 * bar));
    uint64_t base = lo & ~0xFull;
    if ((lo & 6) == 4)
        base |= (uint64_t)pci_read32(bdf, (uint8_t)(0x14 + 4 * bar)) << 32;
    return base;
}

struct vblk {
    uint16_t bdf;
    volatile uint8_t *common, *notify, *device;
    uint32_t notify_mult;
    uint64_t region_base, region_size;
    volatile uint8_t *queue;
    uint16_t last_used, avail_idx;
    uint64_t capacity;
};

/* Locate the configuration structures; the region they span is what the
   partition table maps for the owner. 0 on success. */
static __attribute__((unused)) int vblk_probe(struct vblk *v, uint16_t bdf)
{
    v->bdf = bdf;
    v->common = v->notify = v->device = 0;
    uint64_t lo = ~0ull, hi = 0;
    uint8_t cap = (uint8_t)(pci_read32(bdf, 0x34) & 0xFC);
    for (int guard = 0; cap && guard < 32; guard++) {
        uint32_t w0 = pci_read32(bdf, cap);
        if ((w0 & 0xFF) == 0x09) {
            uint8_t type = (uint8_t)(w0 >> 24);
            uint8_t bar = (uint8_t)(pci_read32(bdf, (uint8_t)(cap + 4)) & 0xFF);
            uint32_t off = pci_read32(bdf, (uint8_t)(cap + 8));
            uint32_t len = pci_read32(bdf, (uint8_t)(cap + 12));
            uint64_t a = vblk_bar_base(bdf, bar) + off;
            if (type >= 1 && type <= 4) {
                if (a < lo) lo = a;
                if (a + len > hi) hi = a + len;
            }
            if (type == 1) v->common = (volatile uint8_t *)a;
            if (type == 2) {
                v->notify = (volatile uint8_t *)a;
                v->notify_mult = pci_read32(bdf, (uint8_t)(cap + 16));
            }
            if (type == 4) v->device = (volatile uint8_t *)a;
        }
        cap = (uint8_t)((w0 >> 8) & 0xFC);
    }
    if (!v->common || !v->notify || !v->device)
        return -1;
    v->region_base = lo & ~0xFFFull;
    v->region_size = ((hi + 0xFFF) & ~0xFFFull) - v->region_base;
    return 0;
}

#define VB8(p, o) (*(volatile uint8_t *)((p) + (o)))
#define VB16(p, o) (*(volatile uint16_t *)((p) + (o)))
#define VB32(p, o) (*(volatile uint32_t *)((p) + (o)))
#define VB64(p, o) (*(volatile uint64_t *)((p) + (o)))

/* Reset the device and set up queue 0 in `queue` (VBLK_QUEUE_BYTES). A new
   owner always resets first, so no request of a previous owner completes
   into memory it no longer owns. 0 on success. */
static __attribute__((unused)) int vblk_init(struct vblk *v, void *queue)
{
    pci_write32(v->bdf, 4, pci_read32(v->bdf, 4) | 0x6); /* memory space, bus master */
    VB8(v->common, 20) = 0;
    for (int i = 0; i < 1000000 && VB8(v->common, 20); i++)
        __asm__ volatile("pause");
    VB8(v->common, 20) = 1;
    VB8(v->common, 20) = 1 | 2;
    VB32(v->common, 0) = 1;
    uint32_t hi = VB32(v->common, 4);
    if (!(hi & 1))
        return -1; /* no VIRTIO_F_VERSION_1 */
    VB32(v->common, 8) = 0;
    VB32(v->common, 12) = 1u << 9; /* VIRTIO_BLK_F_FLUSH */
    VB32(v->common, 8) = 1;
    VB32(v->common, 12) = 1; /* VIRTIO_F_VERSION_1 */
    VB8(v->common, 20) = 1 | 2 | 8;
    if (!(VB8(v->common, 20) & 8))
        return -2;
    VB16(v->common, 22) = 0;
    uint16_t max = VB16(v->common, 24);
    if (max < VBLK_QSIZE)
        return -3;
    VB16(v->common, 24) = VBLK_QSIZE;
    uint8_t *q = queue;
    for (unsigned i = 0; i < VBLK_QUEUE_BYTES; i++)
        q[i] = 0;
    v->queue = q;
    VB64(v->common, 32) = (uint64_t)q;          /* descriptors: 16 * 16 bytes */
    VB64(v->common, 40) = (uint64_t)q + 0x1000; /* driver (available) ring */
    VB64(v->common, 48) = (uint64_t)q + 0x2000; /* device (used) ring */
    VB16(v->common, 28) = 1;
    VB8(v->common, 20) = 1 | 2 | 4 | 8;
    v->last_used = 0;
    v->avail_idx = 0;
    v->capacity = VB64(v->device, 0);
    return 0;
}

/* One request of type 0 (read), 1 (write) or 4 (flush); `hdr` is 16 bytes and
   `status` one byte of identity-mapped scratch. Returns the virtio status
   (0 = OK) or -1 on a timeout. */
static __attribute__((unused)) int vblk_request(struct vblk *v, uint32_t type, uint64_t lba, void *buf, uint32_t sectors,
                        volatile uint8_t *hdr, volatile uint8_t *status)
{
    volatile uint8_t *d = v->queue;
    VB32(hdr, 0) = type;
    VB32(hdr, 4) = 0;
    VB64(hdr, 8) = lba;
    *status = 0xFF;
    unsigned n = 0;
    VB64(d, 0) = (uint64_t)hdr;
    VB32(d, 8) = 16;
    VB16(d, 12) = 1; /* NEXT */
    VB16(d, 14) = 1;
    n = 1;
    if (type != 4) {
        VB64(d, 16) = (uint64_t)buf;
        VB32(d, 24) = sectors * 512u;
        VB16(d, 28) = (uint16_t)(1 | (type == 0 ? 2 : 0)); /* NEXT, WRITE when the device writes */
        VB16(d, 30) = 2;
        n = 2;
    }
    VB64(d, 16 * n) = (uint64_t)status;
    VB32(d, 16 * n + 8) = 1;
    VB16(d, 16 * n + 12) = 2;
    VB16(d, 16 * n + 14) = 0;
    volatile uint8_t *avail = v->queue + 0x1000;
    VB16(avail, 4 + 2 * (v->avail_idx % VBLK_QSIZE)) = 0;
    __asm__ volatile("mfence" ::: "memory");
    v->avail_idx++;
    VB16(avail, 2) = v->avail_idx;
    __asm__ volatile("mfence" ::: "memory");
    VB16(v->notify, (uint32_t)VB16(v->common, 30) * v->notify_mult) = 0;
    volatile uint8_t *used = v->queue + 0x2000;
    for (uint64_t spin = 0; VB16(used, 2) == v->last_used; spin++) {
        if (spin > 2000000000ull)
            return -1;
        __asm__ volatile("pause" ::: "memory");
    }
    v->last_used++;
    __asm__ volatile("mfence" ::: "memory");
    return *status;
}
#endif
