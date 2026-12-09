# Milestone 1 part B: requests to the Amae project

What the kernel protocol needed from the Amae toolchain pinned in
`tools/amae.lock` (compiler and wasm runtime: `feat/freestanding-wasm`
097e44b; relations library: `lib/bonds.amae` from `feat/bonds` 61770ee), what
was missing, and how the protocol works around it. Each reproducer is
minimal and runs against the pinned commit.

## 1. Letters and machine answers reach no soul on the wasm platform

`runtime/wasm/wasm.c` counts every `EVENT_LETTER` and `EVENT_ANSWER` as
dropped (`w->dropped++`, "letters between instances arrive with PR 3"), and
the compiler has neither `soul NAME is elsewhere` nor `ask machine` (the
reference lists both words as contextual and not implemented). A protocol
cannot hear its peers or the lineage owner, and cannot call `lineage_read`,
`lineage_write`, `slot_stop` or `slot_start` from Amae.

Reproducer: compile any program for `--platform=wasm`, deliver a letter
event to `amae_step`; the program's souls see nothing and the world's
`dropped` counter grows.

Workaround (not a substitute for the protocol): `protocol/platform.c`
replaces `runtime/wasm/wasm.c`. It turns every event into one JSON line of
the world (`hear world`) and every line a soul says into an import call. It
carries text only; every decision is made by `protocol/protocol.amae`. When
PR 3 (elsewhere souls) and PR 4 (`ask machine`) land, the peers become
elsewhere souls and the requests become `ask machine`, and the file goes.

## 2. `hear world` is refused for `--platform=wasm` and `bare`

The compiler rejects `hear world` outside the hosted platform, although the
core supports world sources (`AMAE_EVENT_WORLD`). The protocol is therefore
compiled with `AMAE_PLATFORM=hosted`, and its generated `main` is called once
by the platform layer only to learn the program.

Reproducer: `printf 'written by "a"\nsoul s\n    hear world into x\nend\n' |
AMAE_PLATFORM=wasm build/tc-core` fails; with `AMAE_PLATFORM=hosted` it
compiles.

Request: allow `hear world` on wasm when the host feeds world events, or
give the wasm platform a documented event-to-world hook.

## 3. Positional start arguments end the program with usage (64)

`amae_world_start` treats every argument other than `--feelings` and
`--patience=N` as an error and exits 64, but spec section 10 starts the
protocol module with the arguments `protocol` and the kernel ID. The
platform layer reads them itself and starts the world without them.

Reproducer: deliver a start event with arguments `protocol 0` to a module
built by the pinned `runtime/wasm/wasm.c`; `amae_step` returns 256 + 64.

## 4. `AMAE_CLOCK=monotonic` makes `now` zero

The kernels pass `AMAE_CLOCK=monotonic` (spec section 6). The runtime reads
`AMAE_CLOCK` as a number of seconds, so `now` becomes 0 and `wait N seconds`
never ends. The platform layer hides `AMAE_CLOCK` and gives the event clock
as the monotonic clock.

## 5. Values kept for good in relationships

Every value told between two souls stays in the receiver's relationship
record (`Rel.heard`), and letters between souls are kept until read; a
program that lives as long as a kernel grows with every exchange. The
protocol keeps inter-soul traffic to the vote (one letter each way per
round) and keeps its state in notes, which are rewritten in place.

Request: bound `heard` (keep the last value) or document the growth.

## 6. Error messages name lines of the merged program

A run-time error in a program that `learn`s a library reports a line number
that is neither the program's nor the library's line (the protocol's
`line 265` was in a ritual starting at line 268 of protocol.amae). Request:
report the file and its own line.

## 7. Fading inside long rituals

A ritual's own variables fade after 50 of the soul's steps, so a ritual
longer than 50 statements, or a loop that does not `recall` every variable
it needs afterwards, loses values silently (a round number read back as 0).
The protocol splits its work into short rituals; the callers' variables are
held while a ritual runs. Request: a compiler warning for a variable read
more than 50 statements after it was last touched in straight-line code.

The fade cost a machine failure: the lead dispute read its count of quiet
looks before a loop over the lineage and used it after the loop. With the
short lineage of the simulator's golden test the value survived; with the
machine's lineage it faded to nothing, so mediation never let the latecomer
yield. A warning for a variable used after a loop that does not recall it
would have caught it.

## 8. The wasm heap walks every block on every allocation

`runtime/bare/alloc.c`, which `runtime/wasm/alloc.c` includes, is first fit
over all blocks of the heap, allocated ones included, so an allocation
costs as many steps as there are live blocks. The runtime copies a value
whole whenever a variable or a ritual's parameter keeps it (`keep` in
`core/runtime.c`), so every copy of a lineage record (about thirty keys and
five 64-character hashes) makes some seventy allocations. Measured with
wasmtime fuel on the protocol: one tick took a median of 130 million
instructions with a lineage of nine records, and 99.9 % of the step was the
heap walk and the copies; in the graph kernels' WAMR interpreter a step took
long enough to starve the kernel's letter rings, and the third kernel took
the leader for silent.

Reproducer: a program that keeps a map of 30 keys in a note and reads it
into a variable once per tick; the instructions per step grow with the
number of live blocks.

Workaround: `protocol/alloc.c` replaces `runtime/wasm/alloc.c` with the same
boundary tags and coalescing and free lists by size class (deterministic,
the same memory limit), and the protocol keeps its lineage copy record by
record in notes and never hands it whole to a ritual. A tick now takes a
median of 2.9 million instructions with 26 records. Requests: free lists in
the allocator, and a way to read a note or a map entry without copying it.

## 9. `/` gives a fraction, and a fraction prints as a whole number

`(t - t0) / 30000` with integer milliseconds gives a fraction; joined to a
text it prints as a whole number, so two different fractions look equal on
the console while comparing unequal. The protocol keyed a cache on such a
value and recomputed it every second. Request: an integer division
operator, or a documented rule for how fractions print. The protocol now
counts whole periods tick by tick.
