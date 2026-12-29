#include "platform_internal.h"
#include "platform_api_vmcore.h"
#include "wasm_export.h"
#include "wasm_cases.h"
#include "module-host.h"
#include "../../../shared/wasm/abi-fixture.h"
extern const uint8_t graph_probe[], graph_probe_end[];
static struct amae_host host;
static struct amae_host *loading_host;
struct graph_module { wasm_module_inst_t instance; wasm_exec_env_t env; wasm_module_t module; uint8_t *bytes; };
static void report(const char *format, ...)
{ va_list args; va_start(args, format); os_vprintf(format, args); va_end(args); }
static uint8_t *host_memory(void *engine, uint32_t *size)
{
    struct graph_module *m = engine;
    wasm_memory_inst_t memory = wasm_runtime_get_memory(m->instance, 0);
    if (!memory) { *size = 0; return 0; }
    uint64_t n = wasm_memory_get_cur_page_count(memory) * wasm_memory_get_bytes_per_page(memory);
    *size = n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
    return wasm_memory_get_base_address(memory);
}
static int host_call(void *engine, const char *name, unsigned argc,
                     const uint32_t *args, uint32_t *result)
{
    struct graph_module *m = engine;
    wasm_function_inst_t fn = wasm_runtime_lookup_function(m->instance, name);
    uint32_t values[2] = {0};
    for (unsigned i = 0; i < argc; i++) values[i] = args[i];
    if (!fn || !wasm_runtime_call_wasm(m->env, fn, argc, values)) {
        os_printf("ABI %s trap %s\n", KNAME, wasm_runtime_get_exception(m->instance));
        return -1;
    }
    *result = values[0];
    return 0;
}
static void host_console(uint32_t stream, const uint8_t *p, uint32_t n)
{
    os_printf("ABI %s console %u %u ", KNAME, stream, n);
    for (uint32_t i = 0; i < n; i++) os_printf("%02x", (unsigned)p[i]);
    os_printf("\n");
}
static int32_t host_import(wasm_exec_env_t env, unsigned op, uint64_t a,
                           uint32_t b, uint32_t c, uint32_t d)
{
    struct amae_host *h = wasm_runtime_get_custom_data(wasm_runtime_get_module_inst(env));
    if (!h && loading_host) {
        h = loading_host;
        struct graph_module *module = h->engine;
        module->instance = wasm_runtime_get_module_inst(env);
        wasm_runtime_set_custom_data(module->instance, h);
    }
    if (!h) return -22;
    int32_t result = amae_import(h, op, a, b, c, d);
    if (h == &host)
        os_printf("ABI %s import %u %lu %lu %lu %lu %d\n", KNAME, op, a, (uint64_t)b, (uint64_t)c, (uint64_t)d, result);
    return result;
}
static int32_t send_import(wasm_exec_env_t e, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{ return host_import(e, 0, a, b, c, d); }
static int32_t timer_import(wasm_exec_env_t e, uint64_t a)
{ return host_import(e, 1, a, 0, 0, 0); }
static int32_t read_import(wasm_exec_env_t e, uint32_t a, uint32_t b)
{ return host_import(e, 2, a, b, 0, 0); }
static int32_t write_import(wasm_exec_env_t e, uint32_t a, uint32_t b, uint32_t c)
{ return host_import(e, 3, a, b, c, 0); }
static int32_t stop_import(wasm_exec_env_t e, uint32_t a, uint32_t b)
{ return host_import(e, 4, a, b, 0, 0); }
static int32_t start_import(wasm_exec_env_t e, uint32_t a, uint32_t b, uint32_t c)
{ return host_import(e, 5, a, b, c, 0); }
static void console_import(wasm_exec_env_t e, uint32_t a, uint32_t b, uint32_t c)
{ (void)host_import(e, 6, a, b, c, 0); }
static NativeSymbol imports[] = {
    {"letter_send", send_import, "(iiii)i", 0},
    {"timer_set", timer_import, "(I)i", 0},
    {"lineage_read", read_import, "(ii)i", 0},
    {"lineage_write", write_import, "(iii)i", 0},
    {"slot_stop", stop_import, "(ii)i", 0},
    {"slot_start", start_import, "(iii)i", 0},
    {"console", console_import, "(iii)", 0},
};
static int application_contract(wasm_module_t module)
{
    if (wasm_runtime_get_import_count(module) != 7 || wasm_runtime_get_export_count(module) != 4) return -1;
    unsigned seen = 0;
    const unsigned arities[] = {4, 1, 2, 3, 2, 3, 3};
    /* WAMR sorts the registered NativeSymbol array in place. */
    const char *import_names[] = {"letter_send", "timer_set", "lineage_read", "lineage_write", "slot_stop", "slot_start", "console"};
    for (unsigned i = 0; i < 7; i++) {
        wasm_import_t import;
        wasm_runtime_get_import_type(module, i, &import);
        if (import.kind != WASM_IMPORT_EXPORT_KIND_FUNC || strcmp(import.module_name, "amae")) return -1;
        unsigned index = 0;
        while (index < 7 && strcmp(import.name, import_names[index])) index++;
        if (index == 7 || (seen & (1u << index))) return -1;
        seen |= 1u << index;
        wasm_func_type_t type = import.u.func_type;
        if (wasm_func_type_get_param_count(type) != arities[index] ||
            wasm_func_type_get_result_count(type) != (index != 6)) return -1;
        if (index != 6 && wasm_func_type_get_result_valkind(type, 0) != WASM_I32) return -1;
        for (unsigned j = 0; j < arities[index]; j++)
            if (wasm_func_type_get_param_valkind(type, j) != (index == 1 ? WASM_I64 : WASM_I32)) return -1;
    }
    seen = 0;
    const char *names[] = {"amae_init", "amae_alloc", "amae_step", "memory"};
    for (unsigned i = 0; i < 4; i++) {
        wasm_export_t export;
        wasm_runtime_get_export_type(module, i, &export);
        unsigned index = 0;
        while (index < 4 && strcmp(export.name, names[index])) index++;
        if (index == 4 || (seen & (1u << index))) return -1;
        seen |= 1u << index;
        if (index == 3) {
            if (export.kind != WASM_IMPORT_EXPORT_KIND_MEMORY) return -1;
        } else {
            if (export.kind != WASM_IMPORT_EXPORT_KIND_FUNC ||
                wasm_func_type_get_param_count(export.u.func_type) != index ||
                wasm_func_type_get_result_count(export.u.func_type) != 1 ||
                wasm_func_type_get_result_valkind(export.u.func_type, 0) != WASM_I32) return -1;
            for (unsigned j = 0; j < index; j++)
                if (wasm_func_type_get_param_valkind(export.u.func_type, j) != WASM_I32) return -1;
        }
    }
    return 0;
}

static void *allocate(mem_alloc_usage_t usage, unsigned size)
{ (void)usage; return os_malloc(size); }
static void *resize(mem_alloc_usage_t usage, bool full_size_mmaped, void *p, unsigned size)
{ (void)usage; if (full_size_mmaped) return NULL; return os_realloc(p, size); }
static void release(mem_alloc_usage_t usage, void *p)
{ (void)usage; os_free(p); }

static void conformance(void)
{
    for (unsigned i = 0; i < WASM_CASE_COUNT; i++) {
        const struct wasm_case *c = &wasm_cases[i];
        char error[256];
        uint8_t *bytes = os_malloc(c->size);
        if (!bytes) abort();
        memcpy(bytes, c->bytes, c->size);
        wasm_module_t module = wasm_runtime_load(bytes, c->size, error, sizeof error);
        if (!module) os_printf("CONF %s %u reject %s\n", KNAME, i, error);
        else if (c->mode == 2 && application_contract(module)) os_printf("CONF %s %u reject invalid Amae contract\n", KNAME, i);
        else if (!*c->function) os_printf("CONF %s %u accepted\n", KNAME, i);
        else {
            InstantiationArgs limits = {262144, 0, c->limit};
            wasm_module_inst_t instance = wasm_runtime_instantiate_ex(module, &limits, error, sizeof error);
            if (!instance) os_printf("CONF %s %u reject %s\n", KNAME, i, error);
            else {
                wasm_exec_env_t env = wasm_runtime_create_exec_env(instance, 262144);
                if (c->mode == 2 && env) {
                    struct graph_module engine = {instance, env, module, bytes};
                    memset(&host, 0, sizeof host);
                    host.engine = &engine; host.memory = host_memory;
                    host.call = host_call; host.console = host_console;
                    wasm_runtime_set_custom_data(instance, &host);
                    int result = abi_fixture(&host, KNAME, report);
                    os_printf("CONF %s %u %s %016lx\n", KNAME, i, result < 0 ? "trap" : "ok", (uint64_t)result);
                    wasm_runtime_destroy_exec_env(env);
                    wasm_runtime_deinstantiate(instance);
                    wasm_runtime_unload(module);
                    os_free(bytes);
                    continue;
                }
                wasm_function_inst_t fn = wasm_runtime_lookup_function(instance, c->function);
                wasm_valkind_t types[4];
                wasm_val_t args[4], result[1];
                memset(args, 0, sizeof args);
                memset(result, 0, sizeof result);
                bool ok = env && fn;
                if (ok && (wasm_func_get_param_count(fn, instance) != c->argc ||
                           wasm_func_get_result_count(fn, instance) > 1)) ok = false;
                if (ok) {
                    wasm_func_get_param_types(fn, instance, types);
                    for (unsigned j = 0; j < c->argc; j++) {
                        args[j].kind = types[j];
                        memcpy(&args[j].of, &c->args[j], 8);
                    }
                    ok = wasm_runtime_call_wasm_a(env, fn, wasm_func_get_result_count(fn, instance), result, c->argc, args);
                }
                uint64_t bits = 0;
                memcpy(&bits, &result[0].of, 8);
                if (ok) os_printf("CONF %s %u ok %016lx\n", KNAME, i, bits);
                else os_printf("CONF %s %u trap %s\n", KNAME, i, wasm_runtime_get_exception(instance));
                if (env) wasm_runtime_destroy_exec_env(env);
                wasm_runtime_deinstantiate(instance);
            }
        }
        if (module) wasm_runtime_unload(module);
        os_free(bytes);
    }
    os_printf("CONF %s done %u\n", KNAME, WASM_CASE_COUNT);
}

static struct graph_module live_module;
static void module_console(uint32_t stream, const uint8_t *p, uint32_t n)
{
    os_printf("MODULE console stream=%u bytes=", stream);
    for (uint32_t i = 0; i < n; i++) os_printf("%02x", (unsigned)p[i]);
    os_printf("\n");
}
static void job_close(struct amae_host *h)
{
    if (!h->engine) return;
    struct graph_module *m = h->engine;
    if (m->env) wasm_runtime_destroy_exec_env(m->env);
    if (m->instance) wasm_runtime_deinstantiate(m->instance);
    if (m->module) wasm_runtime_unload(m->module);
    if (m->bytes) os_free(m->bytes);
    memset(m, 0, sizeof *m); h->engine = 0;
}
static int job_open(struct amae_host *h, unsigned limit, const uint8_t *bytes, uint32_t length)
{
    struct graph_module *m = &live_module;
    memset(m, 0, sizeof *m);
    h->engine = m; h->memory = host_memory; h->call = host_call; h->console = module_console;
    m->bytes = os_malloc(length);
    if (!m->bytes) return -1;
    memcpy(m->bytes, bytes, length);
    char error[256];
    m->module = wasm_runtime_load(m->bytes, length, error, sizeof error);
    if (!m->module) return -1;
    if (application_contract(m->module)) return -1;
    InstantiationArgs limits = {262144, 0, limit};
    loading_host = h;
    m->instance = wasm_runtime_instantiate_ex(m->module, &limits, error, sizeof error);
    loading_host = 0;
    if (!m->instance) return -1;
    m->env = wasm_runtime_create_exec_env(m->instance, 262144);
    if (!m->env) return -1;
    wasm_runtime_set_custom_data(m->instance, h);
    return 0;
}
static int job_resize(struct amae_host *h, uint32_t size)
{
    struct graph_module *m = h->engine;
    wasm_memory_inst_t memory = wasm_runtime_get_memory(m->instance, 0);
    uint64_t pages = wasm_memory_get_cur_page_count(memory);
    if (size / 65536 < pages) return -1;
    return wasm_memory_enlarge(memory, size / 65536 - pages) ? 0 : -1;
}
static void job_fatal(const char *reason)
{ os_printf("MODULE %s fatal %s\n", KNAME, reason); abort(); }
#define JOB_KERNEL ((uint32_t)graph_host->kernel)
#define JOB_TIME 0
#define JOB_FATAL job_fatal
#define JOB_REPORT os_printf
#define JOB_REPLAY 0
#include "../../../shared/wasm/module-job.h"
static uint32_t job_lock;

/* ---- the protocol module and the machinery under it (spec section 10) ----
   Letters the machinery and the module send wait in machine_out until the
   Lisp side takes them (operation 18) and an outbox agent puts them on the
   ring (operation 20 sent, 21 not sent). */
struct machine_letter {
    uint32_t state, to, kind, type, len;
    uint8_t bytes[SO_LETTER_MAX_PAYLOAD];
};
enum { OUT_FREE = 0, OUT_QUEUED, OUT_HANDED };
#define MACHINE_OUT 32
static struct machine_letter machine_out[MACHINE_OUT];
static struct amae_host proto;
static struct graph_module proto_module;
static int proto_on;
/* A protocol module that traps (it ran out of memory, or any other fault of
   spec section 6), returns an error or ends is started again cold: the
   lineage, which it reads again, is its state (design 6.18), and a
   snapshot of a module that ran out of memory would only run out again.
   At most PROTO_RESTARTS restarts in any PROTO_WINDOW; past that the module
   stays down until the window has passed, and while it is down this kernel
   serves no other kernel's machine requests, so a leader without a
   protocol is judged deaf and replaced (shared/machine/machinery.h). */
#define PROTO_RESTARTS 3
#define PROTO_WINDOW (3600ull * 1000000000ull)
static struct {
    uint32_t total, in_window, down, inject, opened;
    uint64_t window;
} proto_life;

static int machine_queue(unsigned to, unsigned kind, unsigned type, const void *p, uint32_t len)
{
    if (len > SO_LETTER_MAX_PAYLOAD) return -1;
    for (unsigned i = 0; i < MACHINE_OUT; i++) {
        struct machine_letter *l = &machine_out[i];
        if (l->state != OUT_FREE) continue;
        l->to = to; l->kind = kind; l->type = type; l->len = len;
        memcpy(l->bytes, p, len);
        l->state = OUT_QUEUED;
        return 0;
    }
    return -1;
}
static const struct so_ptable *mach_ptable(void) { return (const struct so_ptable *)(uintptr_t)SO_PTABLE_ADDR; }
#define MACH_SELF ((unsigned)graph_host->kernel)
#define mach_print os_printf
static void *mach_pages(unsigned n)
{
    void *p = graph_host->pages(n);
    if (p) memset(p, 0, (size_t)n * 4096);
    return p;
}
static int mach_send(unsigned to, unsigned type, const void *p, uint32_t len)
{
    return machine_queue(to, SO_LETTER_KIND_SYSTEM, type, p, len);
}
static void ptable_seal_c(struct so_ptable *t)
{
    t->change++;
    t->crc = 0;
    uint32_t c = 0xFFFFFFFFu;
    const uint8_t *b = (const uint8_t *)t;
    for (size_t i = 0; i < sizeof *t; i++) {
        c ^= b[i];
        for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0x82F63B78u : c >> 1;
    }
    t->crc = ~c;
}
static void handoff_request(struct so_handoff_req *q, unsigned k, uint32_t gen)
{
    struct so_ptable *t = (struct so_ptable *)(uintptr_t)SO_PTABLE_ADDR;
    const struct so_partition *p = &t->parts[k];
    unsigned pm = 0;
    for (unsigned i = 0; i < t->ndevice; i++)
        if (t->devices[i].type == SO_DEV_PMTIMER) pm = t->devices[i].port;
    memset(q, 0, sizeof *q);
    q->kernel = k;
    q->part_base = p->base;
    q->part_size = p->size;
    q->tramp_page = SO_TRAMP_BASE + 0x1000ull * k;
    q->park_page = SO_PARK_PAGE;
    q->scratch = t->parts[graph_host->kernel].base + SO_PART_SCRATCH_OFFSET;
    q->pmtimer_port = pm;
    q->bsp_apic = t->bsp_apic;
    q->ncpus = p->ncpus;
    q->generation = gen;
    q->reason = SO_BOOT_BY_LEADER;
    q->starter = (uint32_t)graph_host->kernel;
    for (unsigned i = 0; i < p->ncpus; i++) q->apic_ids[i] = p->apic_ids[i];
    q->ptable = SO_PTABLE_ADDR;
}
static struct so_handoff_req machine_req;
static int32_t mach_stop(unsigned k)
{
    struct so_ptable *t = (struct so_ptable *)(uintptr_t)SO_PTABLE_ADDR;
    if (t->parts[k].state != SO_PART_RUNNING) return 0;
    handoff_request(&machine_req, k, t->parts[k].generation);
    t->parts[k].state = SO_PART_STOPPED;
    ptable_seal_c(t);
    return (int32_t)graph_host->handoff(SO_HANDOFF_FN_STOP_CPUS, &machine_req);
}
static int32_t mach_start(unsigned k, uint32_t gen, uint64_t addr, uint64_t size)
{
    struct so_ptable *t = (struct so_ptable *)(uintptr_t)SO_PTABLE_ADDR;
    if (t->parts[k].state == SO_PART_RUNNING) {
        int32_t rc = mach_stop(k);
        if (rc < 0) return rc;
    }
    handoff_request(&machine_req, k, gen);
    machine_req.image_addr = addr;
    machine_req.image_size = size;
    int32_t rc = (int32_t)graph_host->handoff(SO_HANDOFF_FN_START_PARTITION, &machine_req);
    if (rc == (int32_t)t->parts[k].ncpus) {
        t->parts[k].state = SO_PART_RUNNING;
        t->parts[k].generation = gen;
        t->parts[k].boots++;
        ptable_seal_c(t);
    }
    return rc;
}
static void mach_answer(uint32_t id, const uint8_t *p, uint32_t len)
{
    struct amae_debt *d = &proto.debt;
    for (unsigned i = 0; i < d->request_count; i++) {
        struct amae_request *r = &d->requests[i];
        if (r->id != id || r->state != REQUEST_DISPATCHED || len > sizeof r->bytes) continue;
        r->state = REQUEST_ANSWERED;
        r->length = len;
        memcpy(r->bytes, p, len);
        return;
    }
}
/* the new owner maps the disk registers writable and uncached */
static void mach_device_writable(uint64_t base, uint64_t size)
{
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    for (uint64_t a = base & ~0xFFFull; a < base + size; a += 4096) {
        uint64_t *t = (uint64_t *)(uintptr_t)(cr3 & 0x000FFFFFFFFFF000ull);
        int ok = 1;
        for (int level = 39; level >= 21 && ok; level -= 9) {
            uint64_t e = t[(a >> level) & 511];
            if (!(e & 1) || (e & 0x80)) ok = 0;
            else t = (uint64_t *)(uintptr_t)(e & 0x000FFFFFFFFFF000ull);
        }
        if (!ok) continue;
        t[(a >> 12) & 511] = a | 0x1B; /* present, writable, write-through, uncached */
        __asm__ volatile("invlpg (%0)" ::"r"(a) : "memory");
    }
}
/* a planned lead switch: the old leader names the new one in the table; the
   Lisp side sees the change and refreshes its copy */
static void mach_set_leader(unsigned leader, unsigned standby)
{
    struct so_ptable *t = (struct so_ptable *)(uintptr_t)SO_PTABLE_ADDR;
    t->leader = (uint8_t)leader;
    t->successor = (uint8_t)standby;
    ptable_seal_c(t);
}
/* the Lisp side made the table page writable before it asked (operation 23) */
static void mach_take_table(void) {}
/* the model slot (shared/machine/models.h): the model CPU enters through the
   Lisp entry like every CPU of this kernel, finds its boot info outside the
   partition, and comes here through operation 40 on a native stack of its own */
#define MACH_MODELS 1
#include "../../../shared/infer/worker.h"
static struct model_job graph_model_job;
#define MACH_MODEL_JOB (&graph_model_job)
static struct so_handoff_req model_req;
static void model_request(uint32_t apic)
{
    struct so_ptable *t = (struct so_ptable *)(uintptr_t)SO_PTABLE_ADDR;
    handoff_request(&model_req, (unsigned)graph_host->kernel, t->parts[graph_host->kernel].generation);
    model_req.reason = SO_BOOT_OWN_AP;
    model_req.flags = SO_HANDOFF_F_NO_COPY;
    model_req.entry = graph_host->entry;
    model_req.part_base = SO_MODEL_SCRATCH_BASE; /* the handoff's scratch, below 4 GiB */
    model_req.part_size = SO_MODEL_SCRATCH_SIZE;
    model_req.ncpus = 1;
    model_req.apic_ids[0] = apic;
}
static int32_t mach_model_cpu_start(uint32_t apic)
{
    model_request(apic);
    return (int32_t)graph_host->handoff(SO_HANDOFF_FN_START_PARTITION, &model_req);
}
static void mach_model_cpu_stop(uint32_t apic)
{
    model_request(apic);
    (void)graph_host->handoff(SO_HANDOFF_FN_STOP_CPUS, &model_req);
}
static void mach_seal_table(void) { ptable_seal_c((struct so_ptable *)(uintptr_t)SO_PTABLE_ADDR); }
#include "../../../shared/machine/machinery.h"

static void proto_console(uint32_t stream, const uint8_t *p, uint32_t n)
{
    os_printf("PROTOCOL kernel=%s %s ", KNAME, stream == 1 ? "says" : stream == 2 ? "complains" : "logs");
    for (uint32_t i = 0; i < n; i++) os_printf("%c", p[i] >= 32 && p[i] < 127 ? p[i] : '.');
    os_printf("\n");
}

static uint64_t protocol_open(uint64_t now)
{
    const struct so_ptable *t = mach_ptable();
    const struct so_image *im = 0;
    for (unsigned i = 0; i < t->nimage; i++)
        if (t->images[i].kernel == (uint8_t)SO_IMAGE_PROTOCOL) im = &t->images[i];
    if (!mach_available || !im) return 0;
    struct graph_module *m = &proto_module;
    if (m->env) wasm_runtime_destroy_exec_env(m->env);
    if (m->instance) wasm_runtime_deinstantiate(m->instance);
    if (m->module) wasm_runtime_unload(m->module);
    if (m->bytes) os_free(m->bytes);
    memset(&proto, 0, sizeof proto);
    memset(m, 0, sizeof *m);
    proto_life.opened = 1;
    proto.engine = m; proto.memory = host_memory; proto.call = host_call; proto.console = proto_console;
    proto.service = 1;
    m->bytes = os_malloc((unsigned)im->size);
    if (!m->bytes) return 1;
    memcpy(m->bytes, (const void *)(uintptr_t)im->base, im->size);
    char error[256];
    m->module = wasm_runtime_load(m->bytes, (uint32_t)im->size, error, sizeof error);
    if (!m->module || application_contract(m->module)) { os_printf("PROTOCOL kernel=%s load failed\n", KNAME); return 2; }
    InstantiationArgs limits = {262144, 0, SO_PROTOCOL_PAGES};
    loading_host = &proto;
    m->instance = wasm_runtime_instantiate_ex(m->module, &limits, error, sizeof error);
    loading_host = 0;
    if (!m->instance) return 3;
    m->env = wasm_runtime_create_exec_env(m->instance, 262144);
    if (!m->env) return 4;
    wasm_runtime_set_custom_data(m->instance, &proto);
    uint32_t result;
    if (proto.call(proto.engine, "amae_init", 0, 0, &result) || result) return 5;
    uint8_t event[512];
    memset(event, 0, sizeof event);
    struct so_event header = {SO_EVENT_START, 0, now};
    struct so_event_start_prefix prefix = {SO_AMAE_INTERFACE_VERSION, 2};
    memcpy(event, &header, sizeof header); memcpy(event + 16, &prefix, sizeof prefix);
    unsigned length = job_string(event, 24, "protocol");
    length = job_string(event, length, graph_host->kernel == 1 ? "1" : "2");
    struct so_event_start_tail tail = {proto_life.total, SO_AMAE_DEFAULT_BUDGET, SO_PROTOCOL_PAGES,
        SO_AMAE_ABSENCE_NS, UINT64_C(0x5e1f05), 0, 3};
    memcpy(event + length, &tail, sizeof tail); length += sizeof tail;
    length = job_string(event, length, "AMAE_CLOCK"); length = job_string(event, length, "monotonic");
    length = job_string(event, length, "AMAE_FATE"); length = job_string(event, length, "test");
    length = job_string(event, length, "AMAE_DETERMINISTIC"); length = job_string(event, length, "1");
    proto.debt.now = now;
    /* every present peer arrives as a presence event */
    proto.debt.presence_mask = 1u << graph_host->kernel;
    if (amae_deliver(&proto, event, length, &result) || (result > 1 && result < SO_AMAE_EXIT_BASE)) return 6;
    proto_on = 1;
    os_printf("PROTOCOL kernel=%s start rc=0 bytes=%lu\n", KNAME, im->size);
    return 0;
}

/* The module failed at `now`: start it again now, or later. */
static void protocol_failed(uint64_t now)
{
    proto_on = 0;
    if (!proto_life.window || now - proto_life.window >= PROTO_WINDOW) {
        proto_life.window = now ? now : 1;
        proto_life.in_window = 0;
    }
    if (proto_life.in_window >= PROTO_RESTARTS) {
        proto_life.down = 1;
        os_printf("PROTOCOL kernel=%s down: %u restarts within %lu s, the next start at t=%lu s; "
                  "machine requests of the other kernels are not served meanwhile\n", KNAME,
                  proto_life.in_window, (unsigned long)(PROTO_WINDOW / 1000000000ull),
                  (unsigned long)((proto_life.window + PROTO_WINDOW) / 1000000000ull));
        return;
    }
    proto_life.down = 0;
    proto_life.in_window++;
    proto_life.total++;
    uint64_t rc = protocol_open(now);
    os_printf("PROTOCOL kernel=%s restart=%u cold from the lineage rc=%lu\n", KNAME, proto_life.total,
              (unsigned long)rc);
    if (rc || !proto_on) { proto_on = 0; proto_life.down = 1; }
}

/* One tick of the module and the machinery. */
static void protocol_tick(uint64_t now)
{
    if (proto_life.down && now - proto_life.window >= PROTO_WINDOW) protocol_failed(now);
    if (proto_on) {
        if (now < proto.debt.now) now = proto.debt.now;
        for (unsigned n = 0; n < 32; n++) {
            uint32_t result = 0;
            int ran;
            proto.hears = job_presence() & 7;
            if (proto_life.inject) {
                /* the test of recovery: the step faults as a trap would */
                proto_life.inject = 0;
                ran = -1;
            } else ran = amae_poll(&proto, now, &result);
            if (ran < 0 || (result > 1 && result < SO_AMAE_EXIT_BASE) || result >= SO_AMAE_EXIT_BASE) {
                if (result >= SO_AMAE_EXIT_BASE) os_printf("PROTOCOL kernel=%s exit=%u\n", KNAME, result - SO_AMAE_EXIT_BASE);
                else os_printf("PROTOCOL kernel=%s error result=%u%s\n", KNAME, result, ran < 0 ? " trap" : "");
                protocol_failed(now);
                break;
            }
            if (!ran) break;
        }
    }
    if (proto_on) {
        struct amae_debt *d = &proto.debt;
        unsigned kept = 0;
        for (unsigned i = 0; i < d->out_count; i++) {
            struct amae_letter *l = &d->outgoing[i];
            if (l->peer > 2 || l->peer == graph_host->kernel) continue;
            if (machine_queue(l->peer, SO_LETTER_KIND_PROTOCOL, 0, l->bytes, l->length)) d->outgoing[kept++] = *l;
        }
        d->out_count = kept;
        for (unsigned i = 0; i < d->request_count; i++) {
            struct amae_request *r = &d->requests[i];
            if (r->state != REQUEST_QUEUED) continue;
            if (mach_submit(r->id, r->operation, r->argument, r->argument2, r->bytes, r->length)) break;
            r->state = REQUEST_DISPATCHED;
        }
    }
    (void)mach_poll();
}

/* A letter for the module or the machinery, as received (header + payload). */
static void protocol_letter(const uint8_t *rx)
{
    struct so_letter h;
    memcpy(&h, rx, sizeof h);
    const uint8_t *payload = rx + sizeof h;
    if (h.kind == SO_LETTER_KIND_PROTOCOL) {
        struct amae_debt *d = &proto.debt;
        if (proto_on && d->in_count < AMAE_QUEUE && h.payload_len <= SO_LETTER_MAX_PAYLOAD) {
            struct amae_letter *l = &d->incoming[d->in_count++];
            l->peer = h.src; l->kind = SO_LETTER_KIND_PROTOCOL; l->length = h.payload_len;
            memcpy(l->bytes, payload, h.payload_len);
        }
    } else if (h.type == SO_TYPE_MACHINE_REQ) {
        /* a kernel whose protocol module is down answers nobody either: the
           others judge it deaf and replace it as the leader */
        if (!(proto_life.opened && !proto_on)) mach_serve(payload, h.payload_len);
    }
    else if (h.type == SO_TYPE_MACHINE_ANS) mach_answered(payload, h.payload_len);
}

static uint64_t machine_take(void)
{
    const struct so_ptable *t = mach_ptable();
    for (unsigned i = 0; i < MACHINE_OUT; i++) {
        struct machine_letter *l = &machine_out[i];
        if (l->state != OUT_QUEUED) continue;
        if (t->parts[l->to].state != SO_PART_RUNNING) { l->state = OUT_FREE; continue; }
        l->state = OUT_HANDED;
        return (uint64_t)(uintptr_t)l;
    }
    return 0;
}

/* Operations 16..22 (the Lisp side, kernels/graph/kernel.lisp):
   16 start, 17 tick, 18 take a letter, 19 letter in, 20 letter sent,
   21 letter not sent, 22 take the lead (argument: the standby), 23 take a
   planned lead, 24 is the leader deaf (it answers no forwarded request),
   25 the next step of the protocol module faults (the shell's ptrap). */
static uint64_t machine_work(unsigned operation, uint64_t argument)
{
    switch (operation) {
    case 16: mach_init(0); return protocol_open(argument);
    case 17: protocol_tick(argument); return 0;
    case 18: return machine_take();
    case 19: protocol_letter((const uint8_t *)(uintptr_t)argument); return 0;
    case 20: ((struct machine_letter *)(uintptr_t)argument)->state = OUT_FREE; return 0;
    case 21: ((struct machine_letter *)(uintptr_t)argument)->state = OUT_QUEUED; return 0;
    case 22: if (mach_available) (void)owner_take_lead((unsigned)argument); return 0;
    case 23: if (mach_available && !owner.ready) owner_take_planned(); return 0;
    case 24: return (uint64_t)mach_leader_deaf();
    case 25: if (proto_on) proto_life.inject = 1; return 0;
    }
    return 1;
}

__attribute__((section(".native_entry")))
uint64_t graph_entry(struct graph_services *host, uint64_t operation, uint64_t argument)
{
    graph_host = host;
    if (operation == 40) model_cpu_main(&graph_model_job); /* the model CPU, for good */
    if (operation) {
        while (__atomic_exchange_n(&job_lock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("pause");
        uint64_t result = operation >= 16 ? machine_work((unsigned)operation, argument)
                                          : job_work((unsigned)operation, argument);
        __atomic_store_n(&job_lock, 0, __ATOMIC_RELEASE);
        return result;
    }
    RuntimeInitArgs args;
    memset(&args, 0, sizeof args);
    args.mem_alloc_type = Alloc_With_Allocator;
    args.mem_alloc_option.allocator.malloc_func = allocate;
    args.mem_alloc_option.allocator.realloc_func = resize;
    args.mem_alloc_option.allocator.free_func = release;
    if (!wasm_runtime_full_init(&args)) return 1;
    if (!wasm_runtime_register_natives("amae", imports, sizeof imports / sizeof imports[0])) return 1;
    char error[256];
    uint32_t size = (uint32_t)(graph_probe_end - graph_probe);
    /* WAMR may rewrite load buffers; the boot image stays read-only. */
    uint8_t *bytes = os_malloc(size);
    if (!bytes) return 2;
    memcpy(bytes, graph_probe, size);
    wasm_module_t module = wasm_runtime_load(bytes, size, error, sizeof error);
    if (!module) { os_printf("WASM kernel=%s load=%s\n", KNAME, error); os_free(bytes); wasm_runtime_destroy(); return 3; }
    wasm_module_inst_t instance = wasm_runtime_instantiate(module, 262144, 0, error, sizeof error);
    if (!instance) {
        os_printf("WASM kernel=%s instantiate=%s\n", KNAME, error);
        wasm_runtime_unload(module); os_free(bytes); wasm_runtime_destroy(); return 4;
    }
    wasm_exec_env_t env = wasm_runtime_create_exec_env(instance, 262144);
    wasm_function_inst_t fn = wasm_runtime_lookup_function(instance, "test");
    uint32_t result[2] = {0};
    if (!env || !fn || !wasm_runtime_call_wasm(env, fn, 0, result)) {
        os_printf("WASM kernel=%s trap=%s\n", KNAME, wasm_runtime_get_exception(instance));
        if (env) wasm_runtime_destroy_exec_env(env);
        wasm_runtime_deinstantiate(instance); wasm_runtime_unload(module);
        os_free(bytes); wasm_runtime_destroy();
        return 5;
    }
    os_printf("WASM kernel=%s engine=WAMR export=test result=%x\n", KNAME, result[0]);
    wasm_runtime_destroy_exec_env(env);
    wasm_runtime_deinstantiate(instance);
    wasm_runtime_unload(module);
    os_free(bytes);
    conformance();
    return 0;
}
