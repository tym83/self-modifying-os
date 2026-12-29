/*
 * The selfos UEFI loader (shared/spec.md section 8).
 *
 * The loader decides nothing: it reads the lineage disk, loads per kernel the
 * image its slot cell selects (the other slot when the cell carries the
 * probation or rollback mark, or when the selected image fails its SHA-256),
 * hands time the multiboot2 information a multiboot2 loader would, and enters
 * time's 32-bit entry. It also keeps Boot5341 (copy A) and Boot5342 (copy B)
 * at the front of BootOrder, so that the firmware starts copy B when copy A
 * does not start. Messages go to COM1, the time kernel's serial port.
 */
#include "efi.h"
#include "../../shared/gen/selfos.h"
#include "../../shared/machine/sha256.h"

static struct efi_system_table *st;
static struct efi_boot_services *bs;

void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *a = d;
    const uint8_t *b = s;
    while (n--)
        *a++ = *b++;
    return d;
}

void *memset(void *d, int c, size_t n)
{
    uint8_t *a = d;
    while (n--)
        *a++ = (uint8_t)c;
    return d;
}

int memcmp(const void *x, const void *y, size_t n)
{
    const uint8_t *a = x, *b = y;
    for (; n; n--, a++, b++)
        if (*a != *b)
            return *a - *b;
    return 0;
}

/* ---- COM1 ---- */
static void outb(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" ::"a"(v), "Nd"(port)); }
static uint8_t inb(uint16_t port)
{
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static void putc_(char c)
{
    while (!(inb(0x3F8 + 5) & 0x20))
        ;
    outb(0x3F8, (uint8_t)c);
}
static void puts_(const char *s)
{
    while (*s) {
        if (*s == '\n')
            putc_('\r');
        putc_(*s++);
    }
}
static void putu(uint64_t v)
{
    char b[24];
    int n = 0;
    do
        b[n++] = (char)('0' + v % 10);
    while (v /= 10);
    while (n)
        putc_(b[--n]);
}
static void puthex(const uint8_t *p, int n)
{
    static const char h[] = "0123456789abcdef";
    for (int i = 0; i < n; i++) {
        putc_(h[p[i] >> 4]);
        putc_(h[p[i] & 15]);
    }
}
static __attribute__((noreturn)) void fail(const char *why)
{
    puts_("LOADER failed: ");
    puts_(why);
    puts_("\n");
    for (;;)
        __asm__ volatile("cli; hlt");
}

/* ---- CRC32C, as in shared/spec.md section 1 ---- */
static uint32_t crc32c(uint32_t crc, const void *p, size_t n)
{
    const uint8_t *b = p;
    crc = ~crc;
    while (n--) {
        crc ^= *b++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0x82F63B78u & (0u - (crc & 1)));
    }
    return ~crc;
}

/* ---- memory ---- */
static void *pages_below_4g_as(uint64_t bytes, int type)
{
    uint64_t addr = 0xFFFFFFFFull;
    if (bs->allocate_pages(ALLOCATE_MAX_ADDRESS, type, (bytes + 4095) / 4096, &addr))
        fail("out of memory below 4 GiB");
    /* above everything the kernels own (partitions, shared area, image store
       and build mailboxes end below this) */
    if (addr < SO_BUILD_BASE + 3 * SO_BUILD_STRIDE)
        fail("firmware returned memory inside the kernels' ranges");
    memset((void *)addr, 0, (bytes + 4095) & ~4095ull);
    return (void *)addr;
}
static void *pages_below_4g(uint64_t bytes) { return pages_below_4g_as(bytes, EFI_LOADER_DATA); }

/* ---- the lineage disk ---- */
static struct efi_block_io *disk;
static uint8_t *sector;

static void read_sectors(uint64_t lba, uint64_t count, void *buf)
{
    if (disk->read_blocks(disk, disk->media->media_id, lba, count * SO_SECTOR_SIZE, buf))
        fail("lineage disk read error");
}

static const struct efi_guid block_io_guid = {0x964E5B21, 0x6459, 0x11D2, {0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B}};
static const struct efi_guid device_path_guid = {0x09576E91, 0x6D3F, 0x11D2, {0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B}};
static const struct efi_guid loaded_image_guid = {0x5B1B31A1, 0x9562, 0x11D2, {0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B}};
static const struct efi_guid global_variable_guid = {0x8BE4DF61, 0x93CA, 0x11D2, {0xAA, 0x0D, 0x00, 0xE0, 0x98, 0x03, 0x2B, 0x8C}};
static const struct efi_guid acpi20_guid = {0x8868E871, 0xE4F1, 0x11D3, {0xBC, 0x22, 0x00, 0x80, 0xC7, 0x3C, 0x88, 0x81}};

static void find_disk(void)
{
    uint64_t n;
    efi_handle *handles;
    if (bs->locate_handle_buffer(BY_PROTOCOL, &block_io_guid, 0, &n, &handles))
        fail("no block devices");
    for (uint64_t i = 0; i < n; i++) {
        struct efi_block_io *b;
        if (bs->handle_protocol(handles[i], &block_io_guid, (void **)&b))
            continue;
        if (!b->media->present || b->media->logical_partition || b->media->block_size != SO_SECTOR_SIZE)
            continue;
        if (b->read_blocks(b, b->media->media_id, SO_DISK_HEADER_LBA, SO_SECTOR_SIZE, sector))
            continue;
        const struct so_disk_header *h = (const void *)sector;
        if (h->magic == SO_DISK_MAGIC && h->version == SO_DISK_VERSION) {
            disk = b;
            return;
        }
    }
    fail("no lineage disk");
}

/* The active cell of a two-cell pair (section 9), copied to out; 0 if none. */
static int active_cell(uint64_t lba, void *out, size_t size, size_t crc_off)
{
    uint8_t cells[2][64];
    uint64_t best = 0;
    int found = -1;
    for (int j = 0; j < 2; j++) {
        read_sectors(lba + (uint64_t)j, 1, sector);
        memcpy(cells[j], sector, size);
        uint64_t magic, seq;
        uint32_t crc;
        memcpy(&magic, cells[j], 8);
        memcpy(&seq, cells[j] + 8, 8);
        memcpy(&crc, cells[j] + crc_off, 4);
        memset(cells[j] + crc_off, 0, 4);
        if (magic == SO_CELL_MAGIC && crc32c(0, cells[j], size) == crc && (found < 0 || seq > best)) {
            best = seq;
            found = j;
            memcpy(cells[j] + crc_off, &crc, 4);
        }
    }
    if (found < 0)
        return 0;
    memcpy(out, cells[found], size);
    return 1;
}

/* Load the image of one slot and check it; returns its address or 0. */
static uint8_t *load_slot(uint64_t lba, uint32_t kernel, uint32_t *generation, uint64_t *size)
{
    read_sectors(lba, 1, sector);
    struct so_slot_header h;
    memcpy(&h, sector, sizeof h);
    uint32_t crc = h.crc;
    h.crc = 0;
    if (h.magic != SO_SLOT_MAGIC || h.kernel != kernel || crc32c(0, &h, sizeof h) != crc || !h.size ||
        h.size > (SO_DISK_SLOT_SECTORS - 1) * SO_SECTOR_SIZE)
        return 0;
    uint64_t count = (h.size + SO_SECTOR_SIZE - 1) / SO_SECTOR_SIZE;
    uint8_t *img = pages_below_4g(count * SO_SECTOR_SIZE);
    read_sectors(lba + 1, count, img);
    uint8_t digest[32];
    sha256_buf(img, h.size, digest);
    if (memcmp(digest, h.hash, 32))
        return 0;
    *generation = h.generation;
    *size = h.size;
    return img;
}

/* ---- boot variables ---- */
static size_t wlen(const char16 *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

static void ensure_boot_option(const char16 *var, const char16 *desc, const char16 *path,
                               const uint8_t *dev, size_t devlen)
{
    uint8_t opt[512];
    size_t dl = (wlen(desc) + 1) * 2, pl = (wlen(path) + 1) * 2;
    size_t fplen = devlen + 4 + pl + 4;
    size_t n = 0;
    uint32_t attr = 1; /* LOAD_OPTION_ACTIVE */
    uint16_t fpl = (uint16_t)fplen;
    memcpy(opt + n, &attr, 4); n += 4;
    memcpy(opt + n, &fpl, 2); n += 2;
    memcpy(opt + n, desc, dl); n += dl;
    memcpy(opt + n, dev, devlen); n += devlen;
    opt[n++] = 4; opt[n++] = 4; /* media device path, file path */
    opt[n++] = (uint8_t)(4 + pl); opt[n++] = (uint8_t)((4 + pl) >> 8);
    memcpy(opt + n, path, pl); n += pl;
    opt[n++] = 0x7F; opt[n++] = 0xFF; opt[n++] = 4; opt[n++] = 0;
    uint8_t cur[512];
    uint64_t size = sizeof cur;
    uint32_t a;
    if (st->runtime->get_variable(var, &global_variable_guid, &a, &size, cur) == EFI_SUCCESS && size == n &&
        !memcmp(cur, opt, n))
        return;
    if (st->runtime->set_variable(var, &global_variable_guid,
                                  EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
                                      EFI_VARIABLE_RUNTIME_ACCESS,
                                  n, opt))
        fail("cannot write a boot option");
    puts_("LOADER wrote boot option\n");
}

static void ensure_boot_order(efi_handle image)
{
    struct efi_loaded_image *li;
    if (bs->handle_protocol(image, &loaded_image_guid, (void **)&li))
        fail("no loaded image protocol");
    uint8_t *dp;
    if (bs->handle_protocol(li->device, &device_path_guid, (void **)&dp))
        fail("no device path of the boot partition");
    size_t devlen = 0;
    while (dp[devlen] != 0x7F || dp[devlen + 1] != 0xFF)
        devlen += (size_t)(dp[devlen + 2] | dp[devlen + 3] << 8);
    static const char16 a[] = u"\\EFI\\SELFOS\\LOADA.EFI", b[] = u"\\EFI\\SELFOS\\LOADB.EFI";
    ensure_boot_option(u"Boot5341", u"selfos loader A", a, dp, devlen);
    ensure_boot_option(u"Boot5342", u"selfos loader B", b, dp, devlen);
    uint16_t order[64], want[66];
    uint64_t size = sizeof order;
    uint32_t attr;
    size_t n = 0;
    if (st->runtime->get_variable(u"BootOrder", &global_variable_guid, &attr, &size, order) == EFI_SUCCESS)
        n = size / 2;
    else
        size = 0;
    size_t m = 0;
    want[m++] = 0x5341;
    want[m++] = 0x5342;
    for (size_t i = 0; i < n; i++)
        if (order[i] != 0x5341 && order[i] != 0x5342)
            want[m++] = order[i];
    if (size == m * 2 && !memcmp(order, want, size))
        return;
    if (st->runtime->set_variable(u"BootOrder", &global_variable_guid,
                                  EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
                                      EFI_VARIABLE_RUNTIME_ACCESS,
                                  m * 2, want))
        fail("cannot write BootOrder");
    puts_("LOADER wrote BootOrder 5341,5342\n");
}

/* Which copy is running: A, B, or the first-boot fallback path. */
static char which_copy(efi_handle image)
{
    struct efi_loaded_image *li;
    if (bs->handle_protocol(image, &loaded_image_guid, (void **)&li) || !li->file_path)
        return '?';
    const uint8_t *p = li->file_path;
    for (int guard = 0; guard < 16 && !(p[0] == 0x7F && p[1] == 0xFF); guard++) {
        uint16_t len = (uint16_t)(p[2] | p[3] << 8);
        if (p[0] == 4 && p[1] == 4) {
            const char16 *s = (const char16 *)(p + 4);
            for (size_t i = 0; s[i]; i++)
                if (s[i] == 'L' && s[i + 1] == 'O' && s[i + 2] == 'A' && s[i + 3] == 'D' &&
                    (s[i + 4] == 'A' || s[i + 4] == 'B'))
                    return (char)s[i + 4];
            return 'F';
        }
        p += len;
    }
    return '?';
}

/* ---- ELF loading of time (the multiboot2 kernel) ----
   Time links at fixed addresses that the firmware may use for its own boot
   services data. The loader checks that every range is free once boot
   services end (boot-services, loader or conventional memory) and holds
   neither the loader nor its stack, and copies the segments after
   ExitBootServices. */
struct segment {
    uint64_t paddr, filesz, memsz;
    const uint8_t *src;
};
static struct segment segs[8];
static int nseg;

static int range_free_after_exit(uint64_t start, uint64_t end, efi_handle image)
{
    static struct efi_memory_descriptor map[512];
    uint64_t msize = sizeof map, key, dsize, covered = 0;
    uint32_t dver;
    if (bs->get_memory_map(&msize, map, &key, &dsize, &dver))
        return 0;
    for (uint64_t j = 0; j < msize / dsize; j++) {
        const struct efi_memory_descriptor *d = (const void *)((const uint8_t *)map + j * dsize);
        uint64_t s = d->physical_start, e = s + d->pages * 4096;
        if (e <= start || s >= end)
            continue;
        if (!(d->type == 1 || d->type == 2 || d->type == 3 || d->type == 4 || d->type == 7))
            return 0;
        covered += (e < end ? e : end) - (s > start ? s : start);
    }
    struct efi_loaded_image *li;
    if (bs->handle_protocol(image, &loaded_image_guid, (void **)&li))
        return 0;
    uint64_t ib = (uint64_t)li->image_base, ie = ib + li->image_size, sp;
    __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
    if (ib < end && start < ie)
        return 0;
    if (sp - 65536 < end && start < sp + 65536)
        return 0;
    return covered == end - start;
}

static void plan_elf(const uint8_t *img, uint64_t size, efi_handle image)
{
    if (size < 64 || memcmp(img, "\x7f" "ELF", 4) || img[4] != 2)
        fail("time image is not ELF64");
    uint64_t phoff;
    uint16_t phnum, phentsize;
    memcpy(&phoff, img + 0x20, 8);
    memcpy(&phentsize, img + 0x36, 2);
    memcpy(&phnum, img + 0x38, 2);
    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t *ph = img + phoff + (uint64_t)i * phentsize;
        uint32_t type;
        uint64_t off, paddr, filesz, memsz;
        memcpy(&type, ph, 4);
        memcpy(&off, ph + 8, 8);
        memcpy(&paddr, ph + 24, 8);
        memcpy(&filesz, ph + 32, 8);
        memcpy(&memsz, ph + 40, 8);
        if (type != 1 || !memsz)
            continue;
        if (nseg == 8 || off + filesz > size)
            fail("time image has bad segments");
        uint64_t start = paddr & ~4095ull, end = (paddr + memsz + 4095) & ~4095ull;
        if (!range_free_after_exit(start, end, image))
            fail("time's load address is not free after ExitBootServices");
        segs[nseg].paddr = paddr;
        segs[nseg].filesz = filesz;
        segs[nseg].memsz = memsz;
        segs[nseg].src = img + off;
        nseg++;
    }
}

static void copy_elf(void)
{
    for (int i = 0; i < nseg; i++) {
        memset((void *)segs[i].paddr, 0, segs[i].memsz);
        memcpy((void *)segs[i].paddr, segs[i].src, segs[i].filesz);
    }
}

/* ---- leaving long mode for time's 32-bit multiboot2 entry ---- */
static uint64_t gdt[3] = {0, 0x00CF9A000000FFFFull, 0x00CF92000000FFFFull};
static struct __attribute__((packed)) {
    uint16_t limit;
    uint64_t base;
} gdtr;

__attribute__((noreturn)) void enter32(uint32_t entry, uint32_t mbi, void *gdtr_p);
__asm__(".text\n"
        ".globl enter32\n"
        "enter32:\n"
        "  cli\n"
        "  lgdt (%r8)\n"
        "  movl %ecx, %edi\n"
        "  movl %edx, %esi\n"
        "  leaq 1f(%rip), %rax\n"
        "  pushq $0x08\n"
        "  pushq %rax\n"
        "  lretq\n"
        ".code32\n"
        "1:\n"
        "  movw $0x10, %ax\n"
        "  movw %ax, %ds\n"
        "  movw %ax, %es\n"
        "  movw %ax, %ss\n"
        "  movw %ax, %fs\n"
        "  movw %ax, %gs\n"
        "  movl %cr0, %eax\n"
        "  andl $0x7FFFFFFF, %eax\n"
        "  movl %eax, %cr0\n"
        "  movl $0xC0000080, %ecx\n"
        "  rdmsr\n"
        "  andl $0xFFFFFEFF, %eax\n"
        "  wrmsr\n"
        "  movl %esi, %ebx\n"
        "  movl $0x36D76289, %eax\n"
        "  jmp *%edi\n"
        ".globl enter32_end\n"
        "enter32_end:\n"
        ".code64\n");
extern const uint8_t enter32_end[];

/* The firmware may load the loader above 4 GiB when the machine has memory
   there (the model slot, shared/spec.md). The code after the switch to
   32-bit mode and the GDT it reloads the segments from must lie below 4 GiB,
   so both are copied into a page of loader code below 4 GiB and the loader
   leaves long mode from there. */
static uint8_t *low_exit;
typedef __attribute__((noreturn)) void enter32_fn(uint32_t entry, uint32_t mbi, void *gdtr_p);
static enter32_fn *enter32_low(void)
{
    memcpy(low_exit, gdt, sizeof gdt);
    gdtr.limit = sizeof gdt - 1;
    gdtr.base = (uint64_t)low_exit;
    uint64_t n = (uint64_t)(enter32_end - (const uint8_t *)(uintptr_t)enter32);
    memcpy(low_exit + 64, (const void *)(uintptr_t)enter32, n);
    return (enter32_fn *)(uintptr_t)(low_exit + 64);
}

/* ---- multiboot2 information ---- */
static uint8_t *mbi;
static uint32_t mbi_len;

static void *tag(uint32_t type, uint32_t size)
{
    uint8_t *t = mbi + mbi_len;
    memcpy(t, &type, 4);
    memcpy(t + 4, &size, 4);
    mbi_len = (mbi_len + size + 7) & ~7u;
    return t;
}

static void module(const void *start, uint64_t size, const char *str)
{
    size_t sl = 0;
    while (str[sl])
        sl++;
    uint8_t *t = tag(3, (uint32_t)(16 + sl + 1));
    uint32_t s = (uint32_t)(uint64_t)start, e = (uint32_t)((uint64_t)start + size);
    memcpy(t + 8, &s, 4);
    memcpy(t + 12, &e, 4);
    memcpy(t + 16, str, sl + 1);
}

static char *fmt_image(char *b, const char *name, uint32_t gen)
{
    char *p = b;
    const char *pre = "image ";
    while (*pre)
        *p++ = *pre++;
    while (*name)
        *p++ = *name++;
    *p++ = ' ';
    char d[12];
    int n = 0;
    do
        d[n++] = (char)('0' + gen % 10);
    while (gen /= 10);
    while (n)
        *p++ = d[--n];
    *p = 0;
    return b;
}

efi_status efi_main(efi_handle image, struct efi_system_table *system)
{
    st = system;
    bs = system->boot;
    bs->set_watchdog_timer(0, 0, 0, 0);
    char copy = which_copy(image);
    puts_("LOADER selfos copy=");
    putc_(copy);
    puts_("\n");
    low_exit = pages_below_4g_as(4096, EFI_LOADER_CODE);
    sector = pages_below_4g(4096);
    ensure_boot_order(image);
    find_disk();

    struct so_boot_state state;
    memset(&state, 0, sizeof state);
    state.magic = SO_DISK_MAGIC;
    struct so_lead_cell lead;
    if (!active_cell(SO_DISK_LEAD_LBA, &lead, sizeof lead, offsetof(struct so_lead_cell, crc)))
        fail("no valid lead cell");
    state.leader = lead.leader;
    state.standby = lead.standby;

    static const char *names[3] = {"time", "graph", "graphb"};
    const uint8_t *imgs[3] = {0, 0, 0};
    uint64_t sizes[3] = {0, 0, 0};
    for (uint32_t k = 0; k < 3; k++) {
        struct so_slot_cell cell;
        if (!active_cell(SO_DISK_CELL_LBA + 2 * k, &cell, sizeof cell, offsetof(struct so_slot_cell, crc)))
            continue;
        uint32_t slot = cell.active;
        uint32_t marks = (cell.probation ? 1u : 0) | (cell.rollback ? 2u : 0);
        if (marks)
            slot = 1 - slot;
        uint32_t gen = 0;
        for (int attempt = 0; attempt < 2 && !imgs[k]; attempt++) {
            uint64_t lba = SO_DISK_SLOT_LBA + (2ull * k + slot) * SO_DISK_SLOT_SECTORS;
            imgs[k] = load_slot(lba, k, &gen, &sizes[k]);
            if (!imgs[k]) {
                puts_("LOADER kernel=");
                puts_(names[k]);
                puts_(" slot=");
                putu(slot);
                puts_(" image damaged, trying the other slot\n");
                slot = 1 - slot;
                marks |= 4;
            }
        }
        if (!imgs[k])
            fail("no intact image of a kernel");
        state.slot[k] = slot;
        state.generation[k] = gen;
        state.marks[k] = marks;
        puts_("LOADER kernel=");
        puts_(names[k]);
        puts_(" slot=");
        putu(slot);
        puts_(" gen=");
        putu(gen);
        puts_(" marks=");
        putu(marks);
        puts_(" sha256=");
        uint8_t d[32];
        sha256_buf(imgs[k], sizes[k], d);
        puthex(d, 8);
        puts_("\n");
    }
    if (!imgs[0])
        fail("no time image");
    uint32_t pgen;
    uint64_t psize = 0;
    const uint8_t *proto = load_slot(SO_DISK_PROTOCOL_LBA, SO_IMAGE_PROTOCOL, &pgen, &psize);
    state.protocol_size = (uint32_t)psize;
    uint8_t *state_page = pages_below_4g(4096);
    memcpy(state_page, &state, sizeof state);

    plan_elf(imgs[0], sizes[0], image);
    uint32_t entry = 0;
    {
        /* the multiboot2 entry address tag of time's header */
        const uint8_t *p = imgs[0];
        for (uint64_t off = 0; off + 32 < sizes[0] && off < 32768; off += 8) {
            uint32_t magic;
            memcpy(&magic, p + off, 4);
            if (magic != 0xE85250D6)
                continue;
            uint32_t hlen;
            memcpy(&hlen, p + off + 8, 4);
            for (uint64_t t = off + 16; t < off + hlen;) {
                uint16_t type;
                uint32_t size;
                memcpy(&type, p + t, 2);
                memcpy(&size, p + t + 4, 4);
                if (type == 3)
                    memcpy(&entry, p + t + 8, 4);
                if (type == 0 || !size)
                    break;
                t += (size + 7) & ~7u;
            }
            break;
        }
    }
    if (!entry)
        fail("time has no multiboot2 entry address tag");

    void *rsdp = 0;
    for (uint64_t i = 0; i < st->table_entries; i++)
        if (!memcmp(&st->tables[i].guid, &acpi20_guid, sizeof acpi20_guid))
            rsdp = st->tables[i].table;
    if (!rsdp)
        fail("no ACPI 2.0 RSDP");

    mbi = pages_below_4g(65536);
    mbi_len = 8;
    char sbuf[3][32];
    for (uint32_t k = 0; k < 3; k++)
        if (imgs[k])
            module(imgs[k], sizes[k], fmt_image(sbuf[k], names[k], state.generation[k]));
    if (proto)
        module(proto, psize, "protocol");
    char lead_str[16] = "lead 0 1";
    lead_str[5] = (char)('0' + state.leader);
    lead_str[7] = (char)('0' + state.standby);
    module(state_page, SO_SECTOR_SIZE, lead_str);
    uint8_t *acpi = tag(15, 8 + 36);
    memcpy(acpi + 8, rsdp, 36);
    puts_("LOADER entering time\n");

    /* the memory map tag is filled from the final map; nothing allocates after it */
    uint32_t mmap_at = mbi_len;
    struct efi_memory_descriptor *map = pages_below_4g(65536);
    uint64_t key, dsize;
    uint32_t dver;
    for (int tries = 0;; tries++) {
        uint64_t msize = 65536;
        if (bs->get_memory_map(&msize, map, &key, &dsize, &dver))
            fail("GetMemoryMap");
        mbi_len = mmap_at;
        uint64_t n = msize / dsize;
        uint8_t *t = tag(6, (uint32_t)(16 + n * 24));
        uint32_t esize = 24, ever = 0;
        memcpy(t + 8, &esize, 4);
        memcpy(t + 12, &ever, 4);
        for (uint64_t i = 0; i < n; i++) {
            const struct efi_memory_descriptor *d = (const void *)((const uint8_t *)map + i * dsize);
            uint32_t type;
            switch (d->type) {
            case 1: case 2: case 3: case 4: case 7: type = 1; break; /* loader, boot services, free */
            case 9: type = 3; break;                                 /* ACPI reclaimable */
            case 10: type = 4; break;                                /* ACPI NVS */
            default: type = 2; break;
            }
            uint64_t base = d->physical_start, len = d->pages * 4096;
            uint32_t zero = 0;
            memcpy(t + 16 + i * 24, &base, 8);
            memcpy(t + 24 + i * 24, &len, 8);
            memcpy(t + 32 + i * 24, &type, 4);
            memcpy(t + 36 + i * 24, &zero, 4);
        }
        tag(0, 8);
        memcpy(mbi, &mbi_len, 4);
        if (bs->exit_boot_services(image, key) == EFI_SUCCESS)
            break;
        if (tries > 4)
            fail("ExitBootServices");
    }
    copy_elf();
    enter32_low()(entry, (uint32_t)(uint64_t)mbi, &gdtr);
}
