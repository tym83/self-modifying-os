#include "platform_internal.h"
#include "platform_api_vmcore.h"
#include "wasm_export.h"
extern const uint8_t graph_probe[], graph_probe_end[];

static void *allocate(mem_alloc_usage_t usage, unsigned size)
{ (void)usage; return os_malloc(size); }
static void *resize(mem_alloc_usage_t usage, bool full_size_mmaped, void *p, unsigned size)
{ (void)usage; if (full_size_mmaped) return NULL; return os_realloc(p, size); }
static void release(mem_alloc_usage_t usage, void *p)
{ (void)usage; os_free(p); }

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
    wasm_runtime_destroy();
    return 0;
}
