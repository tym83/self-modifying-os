# Addition to the milestone 0.5 brief: the module event contract (from the Amae design 6.3a)

This replaces the import and return-code details in m05.md item 4 where they differ. Write the byte layout into `shared/spec.md` (section "Module events"), generated into C and Lisp; it is the single source, and the Amae project builds its WebAssembly runtime on it.

Exports: `memory`, `amae_init() -> i32`, `amae_alloc(len) -> ptr` (buffer where the kernel places the next event), `amae_step(ptr, len) -> i32`: 0 = all souls wait for an event; 1 = round budget ran out, more to do (the kernel calls again with a `continue` event); 2..255 = error, of which 3 = stack drift; 256 + exit code = the program ended.

Every event: little-endian, 4-byte aligned, fixed header `u32 kind, u32 flags (0), u64 time_ns` (kernel monotonic time; logical journal time on the time kernel — the module's only clock). Byte strings are `u32 length` + bytes, padded to 4. Kinds:
- `start`: u32 interface version (host refuses unknown), args (u32 count + strings), u32 run count, u32 round budget (default 10000 rounds per call), u32 memory limit in pages, u64 absence period ns (OS: 5 s), u64 seed, u64 wall-clock ns at start, name=value pairs (u32 count + string pairs; includes AMAE_CLOCK, AMAE_FATE, AMAE_DETERMINISTIC).
- `letter`: u32 sending instance, u32 letter kind (1 = Amae), payload string (<= 4 KiB).
- `space`: u32 instance whose ring has room again.
- `timer`: u64 deadline that fired.
- `answer`: u32 request id, answer string.
- `presence`: u32 instance, u32 state (0 absent, 1 back).
- `continue`: no body.

Imports from module "amae" (exactly these, no clock import):
- `letter_send(to, kind, ptr, len) -> i32`: 1 sent, 0 ring full (a `space` event follows later), < 0 error.
- `timer_set(deadline_ns: i64) -> i32`.
- `lineage_read(req, gen) -> i32`, `lineage_write(req, ptr, len) -> i32`, `slot_stop(req, slot) -> i32`, `slot_start(req, slot, gen) -> i32`: asynchronous; the result arrives as an `answer` event with the same request id. At this milestone the kernel may answer with a documented "not available yet" code, but the request/answer path must be real.
- `console(stream, ptr, len)`: stream 1 says, 2 complains, 3 logs.

Unanswered requests are part of the host's debt in a snapshot and must be answered exactly once after a move. Update the conformance ABI module, the migration test and spec.md accordingly.
