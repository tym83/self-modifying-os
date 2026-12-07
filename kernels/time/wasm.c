/* wasm3 runs on a private native stack; linear memory uses pages.c via libc. */
#include "kernel.h"
#include "wasm-config.h"
#include "wasm3.h"
#include "m3_env.h"
#include "wasm_cases.h"
#include "module-host.h"
#include "../../shared/wasm/abi-fixture.h"

struct time_module { IM3Runtime runtime; IM3Module module; IM3Environment environment; };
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
    if (h == &host)
        kprintf("ABI time import %u %lu %lu %lu %lu %d\n", op, a[0], a[1], a[2], a[3], result);
    if (op != 6) *(int32_t *)sp = result;
    return 0;
}
static M3Result host_bind(IM3Module module)
{
    if (module->numFuncImports != 7 || module->numExports != 4)
        return "invalid Amae import/export contract";
    uint32_t memory_index;
    if (m3_FindExportedMemory(module, "memory", &memory_index) || memory_index != 0)
        return "missing Amae memory export";
    const char *names[] = {"letter_send", "timer_set", "lineage_read", "lineage_write", "slot_stop", "slot_start", "console"};
    const char *types[] = {"i(iiii)", "i(I)", "i(ii)", "i(iii)", "i(ii)", "i(iii)", "v(iii)"};
    for (unsigned i = 0; i < 7; i++) {
        M3Result error = m3_LinkRawFunctionEx(module, "amae", names[i], types[i], host_import, (void *)(uintptr_t)i);
        if (error) return error;
    }
    const char *exports[] = {"amae_init", "amae_alloc", "amae_step"};
    for (unsigned i = 0; i < 3; i++) {
        IM3Function fn;
        M3Result error = m3_FindFunction(&fn, module->runtime, exports[i]);
        if (error) return error;
        if (m3_GetArgCount(fn) != i || m3_GetRetCount(fn) != 1 || m3_GetRetType(fn, 0) != c_m3Type_i32)
            return "invalid Amae export signature";
        for (unsigned j = 0; j < i; j++)
            if (m3_GetArgType(fn, j) != c_m3Type_i32) return "invalid Amae export parameter";
    }
    return 0;
}

extern const u8 wasm_probe[], wasm_probe_end[];
extern u64 on_stack(void *top, u64 (*fn)(void *), void *arg);

static struct time_module live_module;
static int module_replay;
static u32 module_hears;
static void module_console(uint32_t stream, const uint8_t *p, uint32_t n)
{
    if (module_replay) return;
    kprintf("MODULE console stream=%u bytes=", stream);
    for (uint32_t i = 0; i < n; i++) kprintf("%02x", (u32)p[i]);
    kprintf("\n");
}
static void job_close(struct amae_host *h)
{
    if (!h->engine) return;
    struct time_module *m = h->engine;
    m3_FreeRuntime(m->runtime); m3_FreeEnvironment(m->environment);
    memset(m, 0, sizeof *m); h->engine = 0;
}
static int job_open(struct amae_host *h, unsigned limit, const uint8_t *bytes, uint32_t length)
{
    struct time_module *m = &live_module;
    memset(m, 0, sizeof *m);
    h->engine = m; h->memory = host_memory; h->call = host_call; h->console = module_console;
    m->environment = m3_NewEnvironment();
    m->runtime = m->environment ? m3_NewRuntime(m->environment, 262144, h) : 0;
    if (!m->runtime) return -1;
    M3Result error = m3_SetResourceLimit(m->runtime, c_m3Limit_MemoryBytes, (u64)limit * 65536);
    if (!error) error = m3_ParseModule(m->environment, &m->module, bytes, length);
    if (!error) error = m3_LoadModule(m->runtime, m->module);
    if (!error) error = host_bind(m->module);
    if (!error) error = m3_CompileModule(m->module);
    if (error) { kprintf("MODULE time load %s\n", error); return -1; }
    return 0;
}
static int job_resize(struct amae_host *h, uint32_t size)
{
    struct time_module *m = h->engine;
    return ResizeMemory(m->runtime, m->module->memories[0], size / 65536) ? -1 : 0;
}
#define JOB_KERNEL 0u
#define JOB_TIME 1
#define JOB_FATAL panic
#define JOB_REPORT kprintf
#define JOB_REPLAY module_replay
#include "../../shared/wasm/module-job.h"
static void *module_stack;
struct module_operation { unsigned op; u64 now; };
static u64 module_on_stack(void *data)
{
    struct module_operation *request = data;
    return job_work(request->op, request->now);
}
void wasm_work(unsigned op, u64 now)
{
    struct module_operation request = {op, now};
    irq_on();
    u64 result = on_stack((u8 *)module_stack + 512 * 4096, module_on_stack, &request);
    irq_off();
    if (result)
        kprintf("MODULE time operation=%u busy\n", op);
}
void wasm_replay_mode(int replay, u32 hears) { module_replay = replay; module_hears = hears; }
u64 wasm_state_hash(void)
{
    struct module_operation request = {6, 0};
    irq_on();
    u64 result = on_stack((u8 *)module_stack + 512 * 4096, module_on_stack, &request);
    irq_off();
    return result;
}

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
        struct time_module engine = {runtime, module, env};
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
    irq_on();
    (void)on_stack((u8 *)stack + 512 * 4096, probe, 0);
    irq_off();
    module_stack = stack;
}
