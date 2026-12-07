/* wasm3 runs on a private native stack; linear memory uses pages.c via libc. */
#include "kernel.h"
#include "wasm3.h"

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
    return value;
}

void wasm_check(void)
{
    void *stack = page_alloc(512);
    if (!stack) panic("wasm native stack allocation");
    (void)on_stack((u8 *)stack + 512 * 4096, probe, 0);
    if (page_free(stack)) panic("wasm native stack release");
}
