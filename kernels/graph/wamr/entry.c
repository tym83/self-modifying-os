#include "platform_internal.h"
#include "platform_api_vmcore.h"
#include "wasm_export.h"
#include "wasm_cases.h"
#include "../../../shared/module-host.h"
#include "../../../shared/wasm/abi-fixture.h"
extern const uint8_t graph_probe[], graph_probe_end[];
static struct amae_host host;
struct graph_module { wasm_module_inst_t instance; wasm_exec_env_t env; };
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
        os_printf("ABI graph trap %s\n", wasm_runtime_get_exception(m->instance));
        return -1;
    }
    *result = values[0];
    return 0;
}
static void host_console(uint32_t stream, const uint8_t *p, uint32_t n)
{
    os_printf("ABI graph console %u %u ", stream, n);
    for (uint32_t i = 0; i < n; i++) os_printf("%02x", (unsigned)p[i]);
    os_printf("\n");
}
static int32_t host_import(wasm_exec_env_t env, unsigned op, uint64_t a,
                           uint32_t b, uint32_t c, uint32_t d)
{
    struct amae_host *h = wasm_runtime_get_custom_data(wasm_runtime_get_module_inst(env));
    int32_t result = amae_import(h, op, a, b, c, d);
    os_printf("ABI graph import %u %lu %lu %lu %lu %d\n", op, a, (uint64_t)b, (uint64_t)c, (uint64_t)d, result);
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
        if (!module) os_printf("CONF graph %u reject %s\n", i, error);
        else if (!*c->function) os_printf("CONF graph %u accepted\n", i);
        else {
            InstantiationArgs limits = {262144, 0, c->limit};
            wasm_module_inst_t instance = wasm_runtime_instantiate_ex(module, &limits, error, sizeof error);
            if (!instance) os_printf("CONF graph %u reject %s\n", i, error);
            else {
                wasm_exec_env_t env = wasm_runtime_create_exec_env(instance, 262144);
                if (c->mode == 2 && env) {
                    struct graph_module engine = {instance, env};
                    memset(&host, 0, sizeof host);
                    host.engine = &engine; host.memory = host_memory;
                    host.call = host_call; host.console = host_console;
                    wasm_runtime_set_custom_data(instance, &host);
                    int result = abi_fixture(&host, "graph", report);
                    os_printf("CONF graph %u %s %016lx\n", i, result < 0 ? "trap" : "ok", (uint64_t)result);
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
                if (ok) os_printf("CONF graph %u ok %016lx\n", i, bits);
                else os_printf("CONF graph %u trap %s\n", i, wasm_runtime_get_exception(instance));
                if (env) wasm_runtime_destroy_exec_env(env);
                wasm_runtime_deinstantiate(instance);
            }
        }
        if (module) wasm_runtime_unload(module);
        os_free(bytes);
    }
    os_printf("CONF graph done %u\n", WASM_CASE_COUNT);
}

__attribute__((section(".native_entry")))
uint64_t graph_entry(struct graph_services *host, uint64_t operation, uint64_t argument)
{
    (void)operation; (void)argument;
    graph_host = host;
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
    if (!module) { os_printf("WASM kernel=graph load=%s\n", error); os_free(bytes); wasm_runtime_destroy(); return 3; }
    wasm_module_inst_t instance = wasm_runtime_instantiate(module, 262144, 0, error, sizeof error);
    if (!instance) {
        os_printf("WASM kernel=graph instantiate=%s\n", error);
        wasm_runtime_unload(module); os_free(bytes); wasm_runtime_destroy(); return 4;
    }
    wasm_exec_env_t env = wasm_runtime_create_exec_env(instance, 262144);
    wasm_function_inst_t fn = wasm_runtime_lookup_function(instance, "test");
    uint32_t result[2] = {0};
    if (!env || !fn || !wasm_runtime_call_wasm(env, fn, 0, result)) {
        os_printf("WASM kernel=graph trap=%s\n", wasm_runtime_get_exception(instance));
        if (env) wasm_runtime_destroy_exec_env(env);
        wasm_runtime_deinstantiate(instance); wasm_runtime_unload(module);
        os_free(bytes); wasm_runtime_destroy();
        return 5;
    }
    os_printf("WASM kernel=graph engine=WAMR export=test result=%x\n", result[0]);
    wasm_runtime_destroy_exec_env(env);
    wasm_runtime_deinstantiate(instance);
    wasm_runtime_unload(module);
    os_free(bytes);
    conformance();
    wasm_runtime_destroy();
    return 0;
}
