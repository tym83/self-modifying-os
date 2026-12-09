# WebAssembly engine conformance set

Executable expectations for the research OS's **MVP + bulk memory +
mutable globals** contract. The brief takes precedence over the older text in
`docs/design.ru.md` §6.18. This is a focused regression set, not the entire official
WebAssembly specification suite.

## Run on a test host

Build these pinned tools in the ignored `deps/` and `build/` directories on the stand:

| Tool | Pin | Configuration |
| --- | --- | --- |
| WABT `wat2wasm`, `wasm-validate` | [1.0.36](https://github.com/WebAssembly/wabt/tree/1.0.36) | Both tools must report exactly `1.0.36` |
| wasm3 CLI | [28ecb9af6d2040e474a70f7cb7f43666740141fb](https://github.com/wasm3/wasm3/tree/28ecb9af6d2040e474a70f7cb7f43666740141fb) (reports 0.9.2) | Interpreter, floating point enabled, no WASI |
| WAMR `iwasm` | [WAMR-2.2.0](https://github.com/bytecodealliance/wasm-micro-runtime/tree/WAMR-2.2.0) | Classic interpreter; `WAMR_BUILD_INTERP=1`, `WAMR_BUILD_FAST_INTERP=0`, `WAMR_BUILD_AOT=0`, `WAMR_BUILD_JIT=0`, `WAMR_BUILD_FAST_JIT=0`, `WAMR_BUILD_BULK_MEMORY=1` |
| Python | 3.9 or later | Standard library only |

Build on the Linux stand with `sh tools/build-wasm-host.sh`. WAMR's release
resolves to commit `217ba3b10c41036f0e9727aa93c2a164dba35e5c`. The script disables
WAMR SIMD and WASI, and records CMake's configuration in its output. The engine
reference-types switch is enabled because both engines put bulk table operations
behind that switch. The restricted load gates reject reference-typed values,
reference instructions, multiple tables and expression element segments while
retaining `table.init`, `elem.drop` and `table.copy` from bulk memory.
The runner never downloads tools. A version string alone does not prove the
source commit or build options; use the pinned build script and retain its output.
The previous wasm3 v0.5.0 pin fails passive data, growth and reverse snapshot
restoration. The new pin passes the host suite; this is not evidence of kernel
embedding conformance. See `docs/briefs/m05-log.md` for stand results.

After building, set executable paths before running:

```sh
export WAT2WASM="$PWD/deps/wabt-1.0.36/bin/wat2wasm"
export WASM_VALIDATE="$PWD/deps/wabt-1.0.36/bin/wasm-validate"
export WASM3_BIN="$PWD/build/wasm3-current/wasm3"
export IWASM_BIN="$PWD/build/wamr/iwasm"
```

```sh
shared/wasm/run.sh wasm3
shared/wasm/run.sh iwasm
```

Both engines must be installed: each invocation tests its selected engine and
performs snapshot migration to the other engine **in both directions**. Missing
peer engines fail; there is no silent snapshot skip. Paths can be supplied via
`WASM3_BIN`, `IWASM_BIN`, `WAT2WASM`, and `WASM_VALIDATE`. Each value is one
executable path, not a shell command. `SNAPSHOT_PEER` selects `wasm3`, `iwasm`, or
`amae` and must differ from the selected engine.

The runner uses a temporary directory and removes generated WAT/Wasm files on
exit. Each case starts a fresh process/instance. Multi-operation tests put their
sequence inside one exported function. A failure in one module does not prevent
checking later modules. Exit status: `0` all checks passed, `1` a module failed,
`2` setup/usage error. Timeout (15 seconds per process), signal termination,
missing executable, unrecognized output and loader failure are failures, never
expected traps. A trap must have exit status 1 and the specified diagnostic kind.
The JSON manifest lists all module files and must match the directory exactly.

## What the CLI host implements

`runner.py` supplies a small contract host around the stock CLIs:

1. **Load gate.** Validate every accepted binary with the restricted WABT profile
   before sending it to an engine. Valid-but-excluded proposal fixtures must pass
   validation with their proposal enabled, then fail restricted validation.
   Rejection is therefore at the **host validation gate**, not a claim about a
   stock engine's own validator. In particular, a runtime instruction trap is
   never accepted as feature rejection. A kernel must implement the same gate
   itself or embed an equivalent restricted validator.
2. **Memory limit at start.** Before loading, clamp the defined memory maximum to
   `min(declared maximum, host page limit)` in binary section 5, preserving the
   initial size and every instruction. Reject an initial size above the limit.
   `memory-grow.wat` has no maximum; the same binary is run with host limits 2
   and 3 pages. Its assertions check old size, exact growth to the limit, `-1`
   above it, overflow growth, and unchanged size after failure. This tests the
   CLI **plus host limiter**, not an unavailable CLI memory-quota switch. The
   ordinary fixture limit is 16 pages; the snapshot module declares 1 page.
3. **ABI fixture.** Assemble and validate the original `abi-echo.wat` first and
   check its exact binary import/export signatures against `expected.json`.
   For CLI execution only, replace its seven imports with the typed Wasm host
   implementations in `fixtures/abi-host.wat.inc`. The fixture checks arguments,
   the 64-bit deadline, host return values, four asynchronous request IDs,
   deferred answer events, duplicate-answer rejection, continue return codes,
   console before letter delivery, and the two exact `hello` payloads. The original
   module stays available for native embedding tests. This exercises Wasm-side
   ABI behavior; **it does not certify C/Lisp/Amae native import bindings**.
4. **Snapshot transport.** Execute through step 3, extract the observed 8-byte
   prefix, and verify every byte from 8 through 65535 is zero in `read_state`.
   Reconstruct the full 65536-byte image from that lossless encoding. Add a
   temporary passive segment and a restore function which copies the entire
   image into a fresh instance on the other engine, drops the transport segment,
   and calls step 4 without calling `amae_init`. Compare both its return (0)
   and complete encoded state with uninterrupted execution on the sender and
   the JSON oracle. Run the reverse direction too. This tests cross-engine
   memory portability, not an engine-specific snapshot API.

These distinctions are deliberate: the stock CLIs do not expose the full OS
embedding interface. Passing this set certifies the described CLI contract host;
native kernel bindings and native snapshot/limit APIs require integration tests
using the original modules. The runner does not label those interfaces as tested.

## Feature flags and binary rejection fixtures

[WABT 1.0.36's feature defaults](https://github.com/WebAssembly/wabt/blob/1.0.36/include/wabt/feature.def)
include bulk memory and mutable globals. There is **no `--enable-bulk-memory`**
flag in that version's normal CLI. Both `wat2wasm` and `wasm-validate` use:

```text
--disable-sign-extension
--disable-saturating-float-to-int
--disable-multi-value
--disable-reference-types
--disable-simd
```

Exceptions, threads, tail calls, typed function references, GC, memory64,
multi-memory, extended const, relaxed SIMD, annotations and code metadata default
to disabled. Their `--enable-*` flags are never passed for accepted modules.
Inventing `--disable-*` flags for default-off proposals would make this pinned
CLI fail. Tool versions and the required profile flags are checked at startup.

Reject modules must still be assembled into real binaries. For each proposal
fixture the assembler and permissive control validation enable **only that
proposal**: remove its `--disable-*` switch if it defaults on, or add its
`--enable-*` switch if it defaults off. Restricted validation then runs with the
unchanged profile. There is no `--enable-all` and no `--no-check`.

WAT cannot express malformed DataCount section order/count directly. The four
`reject-datacount-*.wat` files are valid source seeds with explicit mutation
headers. After a successful control assembly/validation, the runner removes,
duplicates, moves after Code, or changes the count in section 12. It then validates
the resulting binary. LEB128 section lengths are decoded and rewritten, not
patched at guessed offsets. `bulk-init-drop.wat` also requires a positive
DataCount section with value 1; failures are not blamed on unsupported syntax.

The MVP `funcref` table/active element syntax used for `call_indirect` remains
legal with reference types disabled. The rejection fixture uses `externref` and
`ref.null`, which are outside MVP. Additional reject modules cover memory64,
multi-memory and extended constant expressions because the contract says
"everything else", not only the eight named exclusions.

## Cases and their spec basis

These are independently written small tests derived from the semantics exercised
by the official [WebAssembly spec core tests, `wg-2.0`](https://github.com/WebAssembly/spec/tree/wg-2.0/test/core).
They are not copied test files. `spec` arrays in `expected.json` identify the
corresponding upstream tests; OS resource/ABI/snapshot requirements extend them.

| Local cases | Official basis | Expected behavior |
| --- | --- | --- |
| `bulk-init-drop`, DataCount rejects | [bulk.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/bulk.wast), [memory_init.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/memory_init.wast) | Passive initialization, repeated drop, dropped segment becomes empty, bounds and binary validation |
| `bulk-copy` | [memory_copy.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/memory_copy.wast) | Both overlap directions, source/destination bounds, zero-length boundary, unsigned address overflow |
| `bulk-fill` | [memory_fill.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/memory_fill.wast) | Byte truncation, last bytes of memory, zero-length boundary and bounds traps |
| `memory-grow` | [memory_grow.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/memory_grow.wast) | Previous size, unchanged memory size after failed growth, `-1` result |
| `call-depth`, `call-runaway`, `value-stack` | [call.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/call.wast) | Calls and exhaustion; the numeric thresholds come from the OS brief |
| `indirect-type` | [call_indirect.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/call_indirect.wast) | Signature mismatch is an execution trap |
| Integer and memory traps | [i32.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/i32.wast), [i64.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/i64.wast), [load.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/load.wast), [store.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/store.wast), [unreachable.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/unreachable.wast) | Signed overflow, zero division, unreachable and out-of-bounds access |
| `mutable-globals` | [global.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/global.wast) | Exported mutable globals and updates |
| `nan` | [float_exprs.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/float_exprs.wast), [f32_bitwise.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/f32_bitwise.wast), [f64_bitwise.wast](https://github.com/WebAssembly/spec/blob/wg-2.0/test/core/f64_bitwise.wast) | Canonical-NaN arithmetic ignores sign; abs/neg preserve payload bits; unordered comparisons |

Each WAT header gives its checks and expected outcomes. JSON result values are
signed mathematical integers with explicit `i32`/`i64` types; the runner compares
modulo the corresponding width because CLI renderings differ. Floats are checked
inside Wasm and return integer predicates. Arbitrary arithmetic NaN payloads and
NaN signs are not required to match across engines.

`f64-bits.wat` accepts integer bit patterns and returns `i64.reinterpret_f64`
results. Its JSON oracle contains exact hexadecimal patterns for add, subtract,
multiply, divide and square root, including normals, subnormals, ties-to-even,
normal/subnormal boundaries, overflow, and both operand orders of signed-zero
min/max. MVP signed and unsigned conversions to i32/i64 check the last
representable in-range inputs, overflow and NaN traps. Arithmetic NaNs are
checked only with `x != x`. Hexadecimal strings in the manifest are converted
to integers before CLI invocation and compared modulo the declared result width.

`call-depth` enters the exported recursive function with 1023 remaining calls:
including the initial call, exactly 1024 Wasm frames coexist. There is no wrapper
frame. Runaway recursion is non-tail and has no explicit `unreachable` escape.
`value-stack` holds 128 runtime i64 operands in each of 64 frames (65536 bytes),
then consumes every operand and checks 8192. The configured 262144-byte engine
stack allows frame metadata in addition to the required operand capacity. Neither
resource test assumes that the engine's stack-size option counts only values.

## Adding the Amae interpreter

Implement a host executable selected by `AMAE_BIN`; run:

```sh
AMAE_BIN=/path/to/amae-wasm SNAPSHOT_PEER=wasm3 shared/wasm/run.sh amae
```

Its CLI transport is deliberately the same subset as wasm3:

```text
amae-wasm --version
amae-wasm --stack-size 262144 --func EXPORT FILE.wasm [decimal arguments...]
```

On success, print exactly one `Result: SIGNED_DECIMAL` line for the sole result
and exit 0. On a Wasm trap exit 1 and print the canonical trap text from the
`TRAPS` mapping in `runner.py`; do not implement traps by process signals.
Version output is recorded (there is no existing Amae version to pin). The
adapter must execute the provided bytes, not infer results from filenames or the
manifest. Startup validation must complete before invoking code. For a different
transport add an `invoke` adapter while retaining the shared assembly, expected
values, timeout/crash handling and migration checks.

## Native acceptance

`tests/m05.sh` runs m0, both CLI suites and the two kernels. The boot images carry
the original 35 modules as 95 execution/load cases, without expected results.
`kernel-results.py` compares actual values and trap diagnostics to `expected.json`
on the stand. Both native validators enforce the restricted profile themselves.

The **original** `abi-echo.wat` binds native imports in both kernels; its calls,
four asynchronous answers, continuation results, console bytes and outgoing
letter are checked against the manifest transcript. Each kernel has its own
host adapter and pending-debt queues. Only wire definitions and acceptance
orchestration are shared. Native limits use wasm3 resource limits and WAMR
InstantiationArgs, without rewriting the native test binaries.

`shared/wasm/migration.wat` runs 1000 steps on time, 1000 on graph and 1000 back on
time. Its armed timer, pending request and undelivered letter cross with its
full memory. The external test compares every memory byte and console output
with an uninterrupted 3000-step run and an independent expected-state builder.
The halted-source case restores checkpoint 1000 through the existing successor
handoff and checks the loss bound of fewer than 100 steps. QMP reads establish
the snapshot contents, source's last live count, and published replay hash.

## Contract decisions and open questions

- The current English design names WAMR, has exactly seven listed imports,
  and requires a memory-only snapshot. The snapshot fixture follows this rule.
  The separate mutable-global instruction test exercises engine semantics;
  it is not a migratable Amae application.
- The version 1 event ABI, import signatures and status codes are specified
  in `shared/spec.md` section "Module events", following `m05-events.md`.
  The CLI fixture queues four asynchronous requests and delivers four separate
  `answer` events containing -38, the milestone's not-available status.
  `letter_send` returns 1 for sent; `amae_step` returns 0 for waiting or 1 for
  more work. All unspecified import scalars are i32; the timer deadline is i64.
- A call-depth count includes the entry Wasm function, but excludes host frames.
  Value-stack capacity counts live Wasm operand bytes, excluding frame metadata.
- The page cap is a host-enforced per-module maximum, not a process heap limit.
  The CLI host clamps a binary memory maximum; native tests enforce the same
  cap through the actual engines' allocation limits.
- MVP permits nondeterministic arithmetic NaN signs/payloads in some cases.
  NaN signs and payloads are deliberately not constrained; tests use is-NaN.
- General migration may need globals, memory size, tables, and dropped-segment
  state. This fixture deliberately has fixed-size memory and no such persistent
  external state. It does not establish portability of arbitrary modules.
- Stock CLI validation and native import binding differ from an OS embedding.
  The load-gate and ABI-fixture scope above must remain visible in CI reports.
