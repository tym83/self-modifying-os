# Milestone 0.5 work log (append-only)

## 2026-12-06 — baseline and host conformance

Worktree: `feat/m05`, initially clean. Read README, shared/spec.md, design
sections 6.0, 6.6, 6.18 and 14, and the milestone 0 log before changes.
All builds and executions took place on the stand in `/home/ubuntu/m05`.
The milestone 0 checkout `/home/ubuntu/selfos` was not modified. Source edits
were made on the Mac and sent with tar. Builds used nice and at most four jobs.

Commands and observations:

- `git archive HEAD | <stand-wrapper> 'mkdir -p ~/m05 && tar x -C ~/m05 && cd ~/m05 && nice make -j4 check && nice tests/m0.sh'`:
  shared generation check passed; invariant 2 passed on all three images;
  milestone 0 passed 10/10, including forced halt and published-hash replay.
- The stand initially lacked CMake and WABT. Installed CMake using apt on the
  stand and downloaded the WABT 1.0.36 Ubuntu 20.04 release archive into m05/deps.
- Built wasm3 v0.5.0 at `6b8bcb1e07bf26ebef09a7211b0a37a446eafd52` with
  `BUILD_WASI=none`. Original suite: 30 modules passed, 3 failed.
  `bulk-init-drop` and reverse `snapshot` failed at load with `restricted opcode`;
  `memory-grow` returned 0 instead of 1. Source confirmed missing memory.init,
  data.drop and DataCount support in this old release.
- Built wasm3 `28ecb9af6d2040e474a70f7cb7f43666740141fb` (reports 0.9.2) and
  WAMR `WAMR-2.2.0`, commit `217ba3b10c41036f0e9727aa93c2a164dba35e5c`.
  Original host suite passed 33/33 with the newer wasm3, including snapshot
  transport in both directions. No upstream source patches were necessary.
- Added `tools/build-wasm-host.sh` to reproduce the pinned builds. WAMR uses
  classic interpreter, no fast interpreter/AOT/JIT/SIMD/reference types/WASI,
  bulk memory enabled. Restricted validation remains in the contract host.
- Added 37 f64 bit-pattern/conversion cases. Both host engines passed 34/34
  modules with the same exact expected patterns. The f64 probes take runtime
  arguments, so engine arithmetic is executed rather than evaluated by WABT.
- Changed the snapshot fixture's step success result from accumulator value
  70 to contract success code 0; the accumulated value remains in memory.

### Acceptance question raised

Acceptance 3 literally forbids every writable mapping outside the own partition.
This conflicts with the existing shared contract: status pages, writable sides
of letter rings, and context are outside both partitions. For example,
`kernels/time/arch.c:paging_build` derives writable shared mappings from each
region's writer, including `KERNEL_ALL`; `shared/spec.md` explicitly requires
these mappings. The user was asked whether the oracle should permit shared
regions according to writer permissions while rejecting writes to other
partitions and all other pages. No answer has been received yet.

### Scope remaining

This is a host conformance block, not completed milestone 0.5. Neither engine
is embedded in a kernel yet. Page allocators, journalled AP module work, the
event layout/native imports, in-kernel conformance and module migration with
host debt remain unimplemented. `tests/m05.sh` does not exist and has not passed.
No placeholder kernel implementation or replacement acceptance test was added.

### Verbatim baseline PASS output

```text
PASS 1 boot records: COM1 time cpus=0,1, COM2 graph cpus=2,3, table reserved cpus=4,5; QMP RIP: cpu0=0x1102bda cpu1=0x110303b cpu2=0x1011c6d3 cpu3=0x1011c6d3 cpu4=0xfd0a9 cpu5=0xfd0a9; table CPUs outside paging: True
PASS 2a 1000 letters each way: time received LETTERS from=graph to=time data=1000 bad=0 corrupt=0; graph received LETTERS from=time to=graph data=1000 bad=0 corrupt=0
PASS 2b full ring met and resumed: time->graph full_waits=6, graph->time full_waits=2
PASS 3 heartbeat 30 s mutual: time beats t=2..32 (31 lines, all hear graph: True); graph beats t=2..32 (31 lines, all hear time: True)
PASS 2c corruption detected, reported, reset, traffic resumes: CORRUPT kernel=time ring=graph->time reason=3 epoch=1 | REPORT kernel=graph from=time ring=graph->time reason=3 epoch=1 | RESET kernel=graph ring=graph->time epoch=2 | RESYNC kernel=time ring=graph->time epoch=2 | recv_graph after resync reached 1383
PASS 4 restart graph from second image: BOOT kernel=graph gen=2 cpus=2,3 mem=10000000-30000000 reason=leader | RESUME kernel=graph ring=time->graph last_seq=1394 epoch=1 | graph partition bytes at 0x10100000 equal graph-g2.elf (130063 bytes) except the release word: True | time seq_graph 1383 -> 2636, graph recv_time [5] -> [71] | gap lines: []
PASS 5 successor detects silence and restarts time: QMP after halt: cpu0 HLT=True IF=0 rip=0x110414a cpu1 HLT=True IF=0 rip=0x110414a | SILENT kernel=graph peer=time letter_age=53 word_age=50 confirmation=skipped-third-partition-empty | TAKEOVER kernel=graph peer=time gen=1 start rc=2 leader=graph successor=time | BOOT kernel=time gen=1 cpus=0,1 mem=1000000-10000000 reason=restart-by-successor starter=1
PASS 6 time replays its journal to the published state hash: HALT hash=f83ab8d1eba55d46dd4d3b36a4940de1cdd7dee482ef79aebb0302c82cbedf94 index=3533; status page in memory: index=3533 hash=f83ab8d1eba55d46dd4d3b36a4940de1cdd7dee482ef79aebb0302c82cbedf94; REPLAY kernel=time entries=3533 journal=3538 published=f83ab8d1eba55d46dd4d3b36a4940de1cdd7dee482ef79aebb0302c82cbedf94 replayed=f83ab8d1eba55d46dd4d3b36a4940de1cdd7dee482ef79aebb0302c82cbedf94 match=yes
PASS 5b both kernels hear each other after the takeover: HB kernel=time t=43 beat=43 hears=time,graph
PASS 7 invariant 2: inv2 ok /home/ubuntu/m05/build/time.elf inv2 ok /home/ubuntu/m05/build/graph-g1.elf inv2 ok /home/ubuntu/m05/build/graph-g2.elf | planted: bad-apic-base.elf rejected=True .text+0x1100009: wrmsr to MSR 0x1b (allowed: 0xc0000080 IA32_EFER); bad-icr.elf rejected=True .text+0x1100000: names the APIC ICR: 'mov    $0xfee00300,%eax'; bad-vmx.elf rejected=True .text+0x1100000: forbidden instruction 'vmxon  (%rax)'
m0: 10/10 checks passed
```

### Final host rerun after the snapshot return-code correction

Both commands exited 0 with 34 modules passed and 0 failed. The pinned build
configuration reported WASI and fast interpreter disabled, bulk memory enabled,
and reference types disabled. `git diff --check` found no whitespace errors.
The following is the complete stdout/stderr of the two host runs, first wasm3,
then iwasm, with executable paths set as in shared/wasm/README.md.

```text
ENGINE wasm3: Wasm3 v0.9.2 on x86_64
PASS modules/f64-bits.wat:add['0x3ff0000000000000', '0x3ca0000000000000']
PASS modules/f64-bits.wat:add['0x3ff0000000000001', '0x3ca0000000000000']
PASS modules/f64-bits.wat:add['0x0000000000000001', '0x0000000000000001']
PASS modules/f64-bits.wat:add['0x000fffffffffffff', '0x0000000000000001']
PASS modules/f64-bits.wat:add['0x7fefffffffffffff', '0x7fefffffffffffff']
PASS modules/f64-bits.wat:sub['0x3ff0000000000001', '0x3ff0000000000000']
PASS modules/f64-bits.wat:sub['0x0000000000000002', '0x0000000000000001']
PASS modules/f64-bits.wat:sub['0x0010000000000000', '0x0000000000000001']
PASS modules/f64-bits.wat:mul['0x3ff8000000000000', '0x4000000000000000']
PASS modules/f64-bits.wat:mul['0x0000000000000001', '0x3fe0000000000000']
PASS modules/f64-bits.wat:mul['0x0000000000000003', '0x3fe0000000000000']
PASS modules/f64-bits.wat:mul['0x0010000000000000', '0x3fe0000000000000']
PASS modules/f64-bits.wat:div['0x3ff0000000000000', '0x4008000000000000']
PASS modules/f64-bits.wat:div['0x0000000000000003', '0x4000000000000000']
PASS modules/f64-bits.wat:div['0x0010000000000000', '0x4000000000000000']
PASS modules/f64-bits.wat:sqrt['0x4000000000000000']
PASS modules/f64-bits.wat:sqrt['0x0000000000000001']
PASS modules/f64-bits.wat:sqrt['0x0010000000000000']
PASS modules/f64-bits.wat:sqrt['0x8000000000000000']
PASS modules/f64-bits.wat:min['0x0000000000000000', '0x8000000000000000']
PASS modules/f64-bits.wat:min['0x8000000000000000', '0x0000000000000000']
PASS modules/f64-bits.wat:max['0x0000000000000000', '0x8000000000000000']
PASS modules/f64-bits.wat:max['0x8000000000000000', '0x0000000000000000']
PASS modules/f64-bits.wat:nan['0xbff0000000000000']
PASS modules/f64-bits.wat:nan['0x7ff8000000001234']
PASS modules/f64-bits.wat:i32_s['0x41dfffffffc00000']
PASS modules/f64-bits.wat:i32_s['0x41e0000000000000']
PASS modules/f64-bits.wat:i32_u['0x41efffffffe00000']
PASS modules/f64-bits.wat:i32_u['0x41f0000000000000']
PASS modules/f64-bits.wat:i64_s['0x43dfffffffffffff']
PASS modules/f64-bits.wat:i64_s['0x43e0000000000000']
PASS modules/f64-bits.wat:i64_u['0x43efffffffffffff']
PASS modules/f64-bits.wat:i64_u['0x43f0000000000000']
PASS modules/f64-bits.wat:i32_s['0x7ff8000000000000']
PASS modules/f64-bits.wat:i32_u['0x7ff8000000000000']
PASS modules/f64-bits.wat:i64_s['0x7ff8000000000000']
PASS modules/f64-bits.wat:i64_u['0x7ff8000000000000']
PASS modules/bulk-copy.wat:right[]
PASS modules/bulk-copy.wat:left[]
PASS modules/bulk-copy.wat:empty[]
PASS modules/bulk-copy.wat:source_oob[]
PASS modules/bulk-copy.wat:destination_oob[]
PASS modules/bulk-copy.wat:empty_oob[]
PASS modules/bulk-copy.wat:wrap_oob[]
PASS modules/bulk-fill.wat:test[]
PASS modules/bulk-fill.wat:empty[]
PASS modules/bulk-fill.wat:oob[]
PASS modules/bulk-fill.wat:empty_oob[]
PASS modules/bulk-fill.wat:wrap_oob[]
PASS modules/bulk-init-drop.wat:test[]
PASS modules/bulk-init-drop.wat:source_oob[]
PASS modules/bulk-init-drop.wat:destination_oob[]
PASS modules/bulk-init-drop.wat:dropped[]
PASS modules/bulk-init-drop.wat:empty_source_oob[]
PASS modules/bulk-init-drop.wat:empty_destination_oob[]
PASS modules/reject-datacount-missing.wat: reject at contract load gate
PASS modules/reject-datacount-wrong-count.wat: reject at contract load gate
PASS modules/reject-datacount-after-code.wat: reject at contract load gate
PASS modules/reject-datacount-duplicate.wat: reject at contract load gate
PASS modules/call-depth.wat:test[1023]
PASS modules/call-runaway.wat:test[]
PASS modules/value-stack.wat:test[64, 1]
PASS modules/memory-grow.wat:test[2]
PASS modules/memory-grow.wat:test[3]
PASS modules/mutable-globals.wat:test[]
PASS modules/i32-div-zero.wat:test[]
PASS modules/i64-div-zero.wat:test[]
PASS modules/i32-div-overflow.wat:test[]
PASS modules/i64-div-overflow.wat:test[]
PASS modules/unreachable.wat:test[]
PASS modules/memory-bounds.wat:load[]
PASS modules/memory-bounds.wat:store[]
PASS modules/memory-bounds.wat:wrap[]
PASS modules/indirect-type.wat:test[]
PASS modules/nan.wat:f32_canonical[]
PASS modules/nan.wat:f64_canonical[]
PASS modules/nan.wat:payload[]
PASS modules/nan.wat:neg[]
PASS modules/nan.wat:unordered[]
PASS modules/reject-sign-extension.wat: reject at contract load gate
PASS modules/reject-saturating-float-to-int.wat: reject at contract load gate
PASS modules/reject-multi-value.wat: reject at contract load gate
PASS modules/reject-reference-types.wat: reject at contract load gate
PASS modules/reject-simd.wat: reject at contract load gate
PASS modules/reject-threads.wat: reject at contract load gate
PASS modules/reject-exceptions.wat: reject at contract load gate
PASS modules/reject-tail-call.wat: reject at contract load gate
PASS modules/reject-memory64.wat: reject at contract load gate
PASS modules/reject-multi-memory.wat: reject at contract load gate
PASS modules/reject-extended-const.wat: reject at contract load gate
PASS modules/abi-echo.wat:test[]
PASS modules/snapshot.wat:checkpoint[3]
PASS modules/snapshot.wat:checkpoint[4]
ENGINE iwasm: iwasm 2.2.0
PASS snapshot wasm3 -> iwasm: 65536 bytes, step 4
PASS snapshot iwasm -> wasm3: 65536 bytes, step 4
34 modules passed; 0 failed
Scope: CLI contract host; ABI uses an in-module host fixture. See README.
ENGINE iwasm: iwasm 2.2.0
PASS modules/f64-bits.wat:add['0x3ff0000000000000', '0x3ca0000000000000']
PASS modules/f64-bits.wat:add['0x3ff0000000000001', '0x3ca0000000000000']
PASS modules/f64-bits.wat:add['0x0000000000000001', '0x0000000000000001']
PASS modules/f64-bits.wat:add['0x000fffffffffffff', '0x0000000000000001']
PASS modules/f64-bits.wat:add['0x7fefffffffffffff', '0x7fefffffffffffff']
PASS modules/f64-bits.wat:sub['0x3ff0000000000001', '0x3ff0000000000000']
PASS modules/f64-bits.wat:sub['0x0000000000000002', '0x0000000000000001']
PASS modules/f64-bits.wat:sub['0x0010000000000000', '0x0000000000000001']
PASS modules/f64-bits.wat:mul['0x3ff8000000000000', '0x4000000000000000']
PASS modules/f64-bits.wat:mul['0x0000000000000001', '0x3fe0000000000000']
PASS modules/f64-bits.wat:mul['0x0000000000000003', '0x3fe0000000000000']
PASS modules/f64-bits.wat:mul['0x0010000000000000', '0x3fe0000000000000']
PASS modules/f64-bits.wat:div['0x3ff0000000000000', '0x4008000000000000']
PASS modules/f64-bits.wat:div['0x0000000000000003', '0x4000000000000000']
PASS modules/f64-bits.wat:div['0x0010000000000000', '0x4000000000000000']
PASS modules/f64-bits.wat:sqrt['0x4000000000000000']
PASS modules/f64-bits.wat:sqrt['0x0000000000000001']
PASS modules/f64-bits.wat:sqrt['0x0010000000000000']
PASS modules/f64-bits.wat:sqrt['0x8000000000000000']
PASS modules/f64-bits.wat:min['0x0000000000000000', '0x8000000000000000']
PASS modules/f64-bits.wat:min['0x8000000000000000', '0x0000000000000000']
PASS modules/f64-bits.wat:max['0x0000000000000000', '0x8000000000000000']
PASS modules/f64-bits.wat:max['0x8000000000000000', '0x0000000000000000']
PASS modules/f64-bits.wat:nan['0xbff0000000000000']
PASS modules/f64-bits.wat:nan['0x7ff8000000001234']
PASS modules/f64-bits.wat:i32_s['0x41dfffffffc00000']
PASS modules/f64-bits.wat:i32_s['0x41e0000000000000']
PASS modules/f64-bits.wat:i32_u['0x41efffffffe00000']
PASS modules/f64-bits.wat:i32_u['0x41f0000000000000']
PASS modules/f64-bits.wat:i64_s['0x43dfffffffffffff']
PASS modules/f64-bits.wat:i64_s['0x43e0000000000000']
PASS modules/f64-bits.wat:i64_u['0x43efffffffffffff']
PASS modules/f64-bits.wat:i64_u['0x43f0000000000000']
PASS modules/f64-bits.wat:i32_s['0x7ff8000000000000']
PASS modules/f64-bits.wat:i32_u['0x7ff8000000000000']
PASS modules/f64-bits.wat:i64_s['0x7ff8000000000000']
PASS modules/f64-bits.wat:i64_u['0x7ff8000000000000']
PASS modules/bulk-copy.wat:right[]
PASS modules/bulk-copy.wat:left[]
PASS modules/bulk-copy.wat:empty[]
PASS modules/bulk-copy.wat:source_oob[]
PASS modules/bulk-copy.wat:destination_oob[]
PASS modules/bulk-copy.wat:empty_oob[]
PASS modules/bulk-copy.wat:wrap_oob[]
PASS modules/bulk-fill.wat:test[]
PASS modules/bulk-fill.wat:empty[]
PASS modules/bulk-fill.wat:oob[]
PASS modules/bulk-fill.wat:empty_oob[]
PASS modules/bulk-fill.wat:wrap_oob[]
PASS modules/bulk-init-drop.wat:test[]
PASS modules/bulk-init-drop.wat:source_oob[]
PASS modules/bulk-init-drop.wat:destination_oob[]
PASS modules/bulk-init-drop.wat:dropped[]
PASS modules/bulk-init-drop.wat:empty_source_oob[]
PASS modules/bulk-init-drop.wat:empty_destination_oob[]
PASS modules/reject-datacount-missing.wat: reject at contract load gate
PASS modules/reject-datacount-wrong-count.wat: reject at contract load gate
PASS modules/reject-datacount-after-code.wat: reject at contract load gate
PASS modules/reject-datacount-duplicate.wat: reject at contract load gate
PASS modules/call-depth.wat:test[1023]
PASS modules/call-runaway.wat:test[]
PASS modules/value-stack.wat:test[64, 1]
PASS modules/memory-grow.wat:test[2]
PASS modules/memory-grow.wat:test[3]
PASS modules/mutable-globals.wat:test[]
PASS modules/i32-div-zero.wat:test[]
PASS modules/i64-div-zero.wat:test[]
PASS modules/i32-div-overflow.wat:test[]
PASS modules/i64-div-overflow.wat:test[]
PASS modules/unreachable.wat:test[]
PASS modules/memory-bounds.wat:load[]
PASS modules/memory-bounds.wat:store[]
PASS modules/memory-bounds.wat:wrap[]
PASS modules/indirect-type.wat:test[]
PASS modules/nan.wat:f32_canonical[]
PASS modules/nan.wat:f64_canonical[]
PASS modules/nan.wat:payload[]
PASS modules/nan.wat:neg[]
PASS modules/nan.wat:unordered[]
PASS modules/reject-sign-extension.wat: reject at contract load gate
PASS modules/reject-saturating-float-to-int.wat: reject at contract load gate
PASS modules/reject-multi-value.wat: reject at contract load gate
PASS modules/reject-reference-types.wat: reject at contract load gate
PASS modules/reject-simd.wat: reject at contract load gate
PASS modules/reject-threads.wat: reject at contract load gate
PASS modules/reject-exceptions.wat: reject at contract load gate
PASS modules/reject-tail-call.wat: reject at contract load gate
PASS modules/reject-memory64.wat: reject at contract load gate
PASS modules/reject-multi-memory.wat: reject at contract load gate
PASS modules/reject-extended-const.wat: reject at contract load gate
PASS modules/abi-echo.wat:test[]
PASS modules/snapshot.wat:checkpoint[3]
PASS modules/snapshot.wat:checkpoint[4]
ENGINE wasm3: Wasm3 v0.9.2 on x86_64
PASS snapshot iwasm -> wasm3: 65536 bytes, step 4
PASS snapshot wasm3 -> iwasm: 65536 bytes, step 4
34 modules passed; 0 failed
Scope: CLI contract host; ABI uses an in-module host fixture. See README.
```

## Event contract revision

The lead clarified acceptance 3: shared mappings follow partition-table writers.
The earlier acceptance question is resolved. Read the committed m05-events.md
and added the version 1 byte layout to spec.md, with explicit 4-byte wire
alignment and generated C/Lisp layouts. C now asserts every field offset.
Updated the ABI conformance module to asynchronous request signatures and real
separate answer events in its CLI host fixture, including duplicate rejection,
continue codes 1 then 0, and sent code 1. Both host suites: 34 modules passed,
0 failed. `nice make -j4 check` passed on the stand; no handoff bytes changed.

## Physical page allocators

Added independent C and Lisp contiguous-page allocators, bounded by their own
partition-table entries. Time excludes the loaded image and persistent journal;
graph excludes its fixed runtime and per-CPU heaps. Both clear newly allocated
pages, track complete allocation runs, reject invalid/interior/double frees,
and return failure on exhaustion without changing ownership. Each boot runs
2048 allocation/free operations with varying run sizes and permuted release
order, verifies zeroing and retained bytes, and ends with zero used pages.
The first graph build exposed unsupported `mod` syntax in lispc; replaced it
with existing arithmetic primitives. `nice make -j4 check` then passed and
`nice tests/m0.sh` again reported `m0: 10/10 checks passed`, including replay
hash 4bf2df9e48c76c04ec429f22068c8ac15c270ea67d39823f310d319e9e70169b.
Stand evidence: build/pages-build.log and build/pages-m0.log.

## Journalled work on both time CPUs

Added dispatch and completion journal records with work ID, input, CPU and
result. CPU 0 executes its journalled assignments and returns completion through
a release/acquire mailbox; the recorder/AP executes CPU 1 assignments and is
the sole journal writer. Replay recomputes and verifies results, and includes
work counts and ordered results in the published hash. Recovery scans committed
records to rerun an unfinished dispatch without duplicating committed results.
The cold AP now waits for recorder release, matching the restart path.
`nice make -j4 check` and `nice tests/m0.sh` passed on the stand (10/10).
Replay with AP work included matched
`e59694eaeee91e3ce6d7fd16e268c3fe552fdae2d9f236ebded9122c36223959`.
Evidence: build/work-build.log and build/work-m0.log on the stand.

## Freestanding engine embedding

Linked wasm3 into time with our allocation, string, formatting and floating-point
support; no libc library is linked. Its allocations use the time page allocator.
Linked WAMR classic into graph through the Lisp SysV bridge. WAMR uses
WASM_MEM_ALLOC_WITH_USAGE and Lisp page callbacks for both runtime and linear
memory, software bounds checks, no GS-base writes, and no hosted platform.
The graph compiler's original text addresses and handoff bytes are retained;
a separate linker places WAMR C text/data after the Lisp image. Both engines
have a 256-KiB Wasm stack and separate 2-MiB native stacks. SSE2/x87 use nearest
even with gradual underflow.

Problems found and fixed on the stand:
- wasm3's native stack guard used host TLS through FS. The first boot faulted
  at m3_NativeStackLimit, FS:-8. Disabled host TLS through the engine's supported
  M3_THREAD_LOCAL/M3_HAS_THREAD_LOCAL configuration; invocation is serialized.
- A C-to-Lisp callback corrupted the module buffer: C had reused R14/R15 for
  local variables while Lisp expected its CPU block/value stack there. Reserve
  both registers across native C frames; bridges preserve the other SysV
  callee-saved registers. WAMR's native invocation assembly does not use them.
- WAMR's default linear-memory allocator required mmap. Select its documented
  usage-aware allocation callbacks, backed by Lisp pages, rather than adding
  fake mmap/protection functions.

Observed on both serial ports in QEMU:
```
WASM kernel=time engine=wasm3 export=test result=44434241
WASM kernel=graph engine=WAMR export=test result=44434241
```
These are executions of the actual bulk-init-drop.wat binary embedded in the
boot images, not conformance completion claims. `nice make -j4 check` passed,
including inv2 on all images with the engine code present. `nice tests/m0.sh`
passed 10/10, with replay hash
30620ec09e8d6d595574be81fa12991ea8fa92c19180e1032e22d8c28c3c0a06.
Evidence: build/embedded-m0.log, build/probe-build.log and serial probe logs.

## Native conformance and host request debt

Embedded all 34 original modules as 93 independent execution/load cases. The
boot image contains inputs, never expected return values; kernel-results.py
compares serial observations to expected.json on the stand. Native validators
now reject sign extension, saturating conversions, multi-value block/function
types and tail calls. The auditable build-copy adaptations fail closed when
source anchors change; pinned dependency checkouts remain unchanged.

The original ABI module binds seven native imports in each engine. A common
host implementation stores timers, bounded incoming/outgoing letter queues and
asynchronous request debt separately from the engine. Its polling operation
allocates and delivers one event per call. The ABI fixture observes the actual
request/answer path, continuation results, console bytes and queued letter.
This block does not yet establish transport or migration of that host debt.

Stand commands: `nice make -j4 check`; QEMU pc/TCG, six CPUs, 2 GiB;
`python3 shared/wasm/kernel-results.py time build/conf-time.log` and the graph
counterpart. Verbatim results:
```
PASS conformance time: 93 cases, 0 failures
PASS conformance graph: 93 cases, 0 failures
```
All 37 f64 cases agree bit-for-bit between the native engines; NaNs are tested
only through is-NaN. inv2 passes all three images. Evidence: build/conf-time.log,
build/conf-graph.log, build/abi-native-build.log. An initial ABI trace exposed
unspecified high halves of wasm3 i32 argument slots; decoding now explicitly
uses their low 32 bits, while the timer retains all 64 bits.

With native conformance enabled, `nice tests/m0.sh` also passed 10/10
(build/conformance-m0.log). Replay/published hash:
4830e100a161212dcf52898a77a4d9a4af5b653951a2730fb2b2a2e8c51061f9.

Native memory-grow cases now run their unmodified binaries: wasm3's resource
limit and WAMR's InstantiationArgs.max_memory_pages enforce the supplied quota.
After removing build-time maximum rewriting, both native suites still pass
93/93; `nice make -j4 check` remains green (build/quota-build.log).

## External page-table audit

Added tests/page_permissions.py. With QEMU stopped, it obtains CR3 for every
running CPU, reads all present page-table levels through QMP pmemsave, combines
write permissions through the hierarchy, and checks every leaf against private
partitions and the partition table's writer/reader declarations. It also checks
that all required shared mappings exist without aliases. A stand run reported:
`50724 leaf mappings on four CPUs checked against partition writers/readers`.
The audit exposed a metadata issue to fix for the post-takeover check: graph
changed the leader field but left the partition-table region's writer as time.
Graph now updates that writer field in the same sealed table transaction.

The post-takeover audit passes after the metadata correction:
`PASS permissions after takeover: 50724 leaf mappings on four CPUs checked against partition writers/readers`.
The same run passes m0 10/10 (build/pages-takeover.log); inv2 remains green.

## Event work, memory/debt snapshots and successor recovery

Added the full migration exercise: the original Wasm module runs on each
engine, receives start/timer/answer/letter/continue events through its exported
allocation/step functions, and checks its stack pointer and duplicate debts.
Graph takes each module step from an active pair on its interaction-net queue.
Time executes steps from journal ticks. Presence comes from the kernel's
heartbeat view; full module mailboxes remember their peer for a space event.
The native instance quotas use the same limit encoded in the start event.

The context area now contains four 2-MiB slots, two per writer, with read-only
peer mappings. Each snapshot contains the actual full linear memory and the
pointer-free generated debt layout. Alternating slots retain the previous
committed snapshot during a failed publication. The successor claims a snapshot
only after stopping the source CPUs with the accepted handoff code.

The first complete stand migration run reported:
```
PASS 5 bidirectional migration: 1000 wasm3 + 1000 WAMR + 1000 wasm3; memory sha256=e40864a4bf72d78b12d3291053316fe19fabe6ed767ee27412924c73a545a00a; timer/letter/answer each once
PASS 6 halted-source migration: stopped at 440, restored 400, lost 40 < 100; memory sha256=e40864a4bf72d78b12d3291053316fe19fabe6ed767ee27412924c73a545a00a
```
The external oracle reads snapshot headers, debt and every memory byte through
QMP, verifies the transport checksum, compares full memory to an independent
counter/accumulator calculation and to the uninterrupted run, and checks console
bytes. Evidence: build/migration-test.log and build/migration-run/.

The first aggregate m05 attempt passed m0, all four conformance paths and both
migration checks, then correctly rejected the journal: entry 3268 had logical
time 3264 (build/m05-attempt1.log and QMP dump in build/m05-run/). Restart had
reset the recorder clock to the published prefix despite a committed tail.
The recorder now resumes after the entire committed tail, including its last
tick. Incoming snapshots are journalled as byte chunks plus a commit before
restore; ownership changes are journal inputs too. Module memory and host debt
participate in the published state hash and are re-executed during replay with
external effects suppressed. Replay does not consult a live peer snapshot.

The IRQ path now publishes the shared heartbeat word, independently of a long
module call. Native calls enable interrupts; heartbeat letters retain their
normal single-producer queue path. This preserves liveness during replay and
keeps floating-point state untouched in the interrupt handler.

## Complete bulk profile and independent adapters

Inspection found that both engines put bulk table instructions behind their
reference-types build switch. With that switch off, pinned iwasm rejected the
valid new bulk-table.wat with `WASM module load failed: zero byte expected`.
Enabled the internal implementation and extended native validation to reject
reference values/instructions, multiple tables, expression element segments
and custom memory page sizes. The suite now has 35 modules / 95 cases; both
CLI engines and both native engines pass it. The official pins are unchanged.

The second aggregate run passed all seven checks (build/m05-attempt2.log).
Its halted-source case stopped at 1058, restored checkpoint 1000 and lost 58
steps. Unlike the initial shorter halt exercise, checkpoint 1000 carries all
three debts. Both cold and post-takeover permission walks covered 58404 leaves.

Added strict native Amae import/export count, name and signature validation.
The first WAMR gate incorrectly indexed expected arities through the registered
NativeSymbol array: WAMR sorts that array in place (wasm_native.c, qsort).
Using an independent immutable name order fixes the gate; both native suites
again pass 95/95 (build/private-host-build.log and build/conf-{time,graph}.log).

Separated the time and graph host implementations into their kernel trees;
they share generated wire contracts and acceptance drivers, not an executable
host implementation. Snapshot headers now identify the source binary in the
boot-image registry. Engine factories accept registry bytes and validate the
Amae contract before execution; restoration rejects an unknown module.

## Final acceptance

Ran `nice tests/m05.sh` in `/home/ubuntu/m05` on the Linux stand after the
module registry and independent host adapters were integrated. Full output:
`build/m05-verified.log`; host results: `build/m05-host-{wasm3,iwasm}.log`;
milestone-zero results: `build/m05-m0.log`; serial and QMP artifacts:
`build/m05-run/`. No build or guest execution was performed on the Mac, and
the stand's `/home/ubuntu/selfos` checkout was not changed.

Verbatim final acceptance lines:

```text
PASS 1 milestone 0 regression: 10/10
PASS conformance time: 95 cases, 0 failures
PASS conformance graph: 95 cases, 0 failures
PASS 2 conformance: host wasm3/iwasm and native time/graph pass all 35 modules; 37 exact f64 cases agree
PASS 5 bidirectional migration: 1000 wasm3 + 1000 WAMR + 1000 wasm3; memory sha256=e40864a4bf72d78b12d3291053316fe19fabe6ed767ee27412924c73a545a00a; timer/letter/answer each once
PASS 6 halted-source migration: stopped at 1048, restored 1000, lost 48 < 100; memory sha256=e40864a4bf72d78b12d3291053316fe19fabe6ed767ee27412924c73a545a00a
PASS 3 partition memory: 2048 allocation/free cycles per kernel; before: 58404 leaf mappings on four CPUs checked against partition writers/readers; after takeover: 58404 leaf mappings on four CPUs checked against partition writers/readers
PASS 4 journalled parallel work: 93 independently recomputed completions on CPUs 0 and 1; forced-halt replay matches published hash
PASS 7 invariant 2: all three images including embedded engines pass; planted violations rejected by m0
m05: 7/7 checks passed
```

Final failures: none. Earlier failures and their corrections are recorded
above. The implementation uses the permitted shared-memory snapshot transport;
its bounded slots and per-writer permissions are specified in `shared/spec.md`.
The acceptance module uses a 16-page launch limit and checkpoints every 100
steps; the observed halted-source loss was 48 steps. CLI ABI fixtures and
native import bindings are distinct checks, as documented in the conformance
README. This does not claim migration of arbitrary WebAssembly state outside
the Amae memory-only contract. No acceptance check was waived.

Implementation commits, in order (excluding the lead's event-contract commit):
`6de6050`, `8aaca94`, `461a867`, `9406cbf`, `4c17af4`, `89693e3`, `17199b7`,
`42faa2e`, `73a8d8a`, `ce94646`. The accompanying documentation commit records
this final result. All commits are signed off; nothing was pushed.
