/* wasm3 runs on a private native stack; linear memory uses pages.c via libc. */
#include "kernel.h"
#include "wasm3.h"
#include "wasm_cases.h"
#include "../../shared/module-host.h"
#include "../../shared/wasm/abi-fixture.h"

struct time_module { IM3Runtime runtime; IM3Module module; };
static struct amae_host host;
static uint8_t *host_memory(void *engine, uint32_t *size)
{
    struct time_module *m = engine;
    size_t n = 0;
    uint8_t *p = m3_GetMemory(m->module, &n, 0);
    *size = n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
    return p;
}
static int host_call(void *engine, const char *name, unsigned argc,
                     const uint32_t *args, uint32_t *result)
{
    struct time_module *m = engine;
    IM3Function fn;
    M3Result error = m3_FindFunction(&fn, m->runtime, name);
    const void *p[2] = {args, args ? args + 1 : 0};
    if (!error) error = m3_Call(fn, argc, p);
    if (!error) error = m3_GetResultsV(fn, result);
    if (error) kprintf("ABI time trap %s\n", error);
    return error ? -1 : 0;
}
static void host_console(uint32_t stream, const uint8_t *p, uint32_t n)
{
    kprintf("ABI time console %u %u ", stream, n);
    for (uint32_t i = 0; i < n; i++) kprintf("%02x", (u32)p[i]);
    kprintf("\n");
}
static const void *host_import(IM3Runtime runtime, IM3ImportContext ctx,
                               uint64_t *sp, void *memory)
{
    (void)memory;
    struct amae_host *h = m3_GetUserData(runtime);
    unsigned op = (unsigned)(uintptr_t)ctx->userdata;
    uint64_t *args = sp + (op != 6);
    unsigned counts[] = {4, 1, 2, 3, 2, 3, 3};
    uint64_t a[4] = {0};
    for (unsigned i = 0; i < counts[op]; i++)
        a[i] = op == 1 ? args[i] : (uint32_t)args[i];
    int32_t result = amae_import(h, op, a[0], a[1], a[2], a[3]);
    kprintf("ABI time import %u %lu %lu %lu %lu %d\n", op, a[0], a[1], a[2], a[3], result);
    if (op != 6) *(int32_t *)sp = result;
    return 0;
}
static M3Result host_bind(IM3Module module)
{
    const char *names[] = {"letter_send", "timer_set", "lineage_read", "lineage_write", "slot_stop", "slot_start", "console"};
    const char *types[] = {"i(iiii)", "i(I)", "i(ii)", "i(iii)", "i(ii)", "i(iii)", "v(iii)"};
    for (unsigned i = 0; i < 7; i++) {
        M3Result error = m3_LinkRawFunctionEx(module, "amae", names[i], types[i], host_import, (void *)(uintptr_t)i);
        if (error) return error;
    }
    return 0;
}

extern const u8 wasm_probe[], wasm_probe_end[];
extern u64 on_stack(void *top, u64 (*fn)(void *), void *arg);

static u64 probe(void *unused)
{
    (void)unused;
    IM3Environment env = m3_NewEnvironment();
    IM3Runtime runtime = env ? m3_NewRuntime(env, 262144, 0) : 0;
    if (!runtime) panic("wasm3 runtime allocation");
    IM3Module module = 0;
    M3Result error = m3_ParseModule(env, &module, wasm_probe, (u32)(wasm_probe_end - wasm_probe));
    if (!error) error = m3_LoadModule(runtime, module);
    IM3Function fn = 0;
    if (!error) error = m3_FindFunction(&fn, runtime, "test");
    if (!error) error = m3_CallV(fn);
    u32 value = 0;
    if (!error) error = m3_GetResultsV(fn, &value);
    if (error) { kprintf("WASM kernel=time error=%s\n", error); panic("wasm3 probe"); }
    kprintf("WASM kernel=time engine=wasm3 export=test result=%x\n", value);
    m3_FreeRuntime(runtime);
    m3_FreeEnvironment(env);
    for (unsigned i = 0; i < WASM_CASE_COUNT; i++) {
        const struct wasm_case *c = &wasm_cases[i];
        env = m3_NewEnvironment();
        memset(&host, 0, sizeof host);
        runtime = env ? m3_NewRuntime(env, 262144, &host) : 0;
        if (!runtime) panic("conformance runtime allocation");
        if (m3_SetResourceLimit(runtime, c_m3Limit_MemoryBytes, (u64)c->limit * 65536))
            panic("conformance memory limit");
        module = 0;
        error = m3_ParseModule(env, &module, c->bytes, c->size);
        if (!error) {
            error = m3_LoadModule(runtime, module);
            if (error) m3_FreeModule(module);
        }
        struct time_module engine = {runtime, module};
        host.engine = &engine; host.memory = host_memory;
        host.call = host_call; host.console = host_console;
        if (!error && c->mode == 2) error = host_bind(module);
        if (!error) error = m3_CompileModule(module);
        if (error) kprintf("CONF time %u reject %s\n", i, error);
        else if (c->mode == 2) {
            int result = abi_fixture(&host, "time", kprintf);
            kprintf("CONF time %u %s %016lx\n", i, result < 0 ? "trap" : "ok", (u64)result);
        }
        else if (!*c->function) kprintf("CONF time %u accepted\n", i);
        else {
            error = m3_FindFunction(&fn, runtime, c->function);
            const void *args[4] = {&c->args[0], &c->args[1], &c->args[2], &c->args[3]};
            if (!error) error = m3_Call(fn, c->argc, args);
            u64 bits = 0;
            const void *results[1] = {&bits};
            if (!error && m3_GetRetCount(fn)) error = m3_GetResults(fn, 1, results);
            if (error) kprintf("CONF time %u trap %s\n", i, error);
            else kprintf("CONF time %u ok %016lx\n", i, bits);
        }
        m3_FreeRuntime(runtime);
        m3_FreeEnvironment(env);
    }
    kprintf("CONF time done %u\n", WASM_CASE_COUNT);
    return value;
}

void wasm_check(void)
{
    void *stack = page_alloc(512);
    if (!stack) panic("wasm native stack allocation");
    (void)on_stack((u8 *)stack + 512 * 4096, probe, 0);
    if (page_free(stack)) panic("wasm native stack release");
}
