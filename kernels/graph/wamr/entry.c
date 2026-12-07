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

__attribute__((section(".native_entry")))
uint64_t graph_entry(struct graph_services *host, uint64_t operation, uint64_t argument)
{
    graph_host = host;
    if (operation) {
        while (__atomic_exchange_n(&job_lock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("pause");
        uint64_t result = job_work((unsigned)operation, argument);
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
