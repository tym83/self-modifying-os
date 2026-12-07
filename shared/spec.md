# Shared contracts of the kernels (milestone 0)

The machine is laid out for three kernels: `time` (C), `graph` (Lisp) and a
third kernel that will be written in Amae and joins later (its partition is
called `table` in the constants). At milestone 0 the third partition is
reserved and empty: its CPUs, memory, serial port and rings are described in
the partition table, but no image runs there. The kernels share no code
except the handoff blob. What they share are the contracts below: the
partition table, the letter rings, the heartbeat and the handoff calling
convention. Every number and every structure layout is defined exactly once,
in the `selfos-spec` block at the end of this file. `tools/gen-shared.py`
turns that block into `shared/gen/selfos.h` (C) and `shared/gen/selfos.lisp`
(Lisp constants: values, field offsets and `+sizeof-so-x+` structure sizes);
`tools/check-shared.sh` regenerates them and fails if the committed files
differ. All structures are little-endian, naturally aligned, and carry
explicit padding so that every language lays them out identically; the
generator rejects implicit padding and colliding Lisp names.

The graph kernel is compiled by `tools/lispc`, a Lisp compiler that runs under
pinned SBCL on the build host and emits x86-64 through its own assembler; it
shares no code generator with the C kernel. When the graph kernel gains its
WebAssembly engine, that engine is WAMR (classic interpreter, written in C)
linked in as an object, not wasmi.

Kernel IDs: `time` = 0, `graph` = 1, `table` (the third partition) = 2.
A partition is `PART_RUNNING`, `PART_STOPPED` (between a stop and a start)
or `PART_EMPTY` (reserved, no kernel yet).

## 1. Partition table

The machine has 6 CPUs and 2 GiB of RAM. The leader kernel (`time` at cold
boot) writes the partition table at `PTABLE_ADDR`. It describes, per kernel,
the CPUs by local APIC ID, one physical memory range and the devices (one
16550 serial port per kernel: COM1 for `time`, COM2 for `graph`, COM3 for
`table`), plus the shared regions: the partition table page itself, one status
page per kernel, the letter rings, the shared context area and the image
store.

Region writers and readers are kernel IDs; `KERNEL_ALL` (0xFE) means every
kernel, `KERNEL_NONE` (0xFF) means none (only the handoff code touches the
low pages, and the image store is read-only after cold boot). `readers` is a
bit mask of kernel IDs. Every kernel derives its own page tables from this
list: writable if it is the writer, read-only if it is a reader, unmapped
otherwise.

| Region | Physical range | Writer | Readers |
|---|---|---|---|
| low pages: trampolines and park stub | `0x8000`–`0xC000` | handoff code only | — |
| `time` partition | `0x01000000`–`0x10000000` | `time` | — |
| `graph` partition | `0x10000000`–`0x30000000` | `graph` | — |
| `table` partition | `0x30000000`–`0x50000000` | `table` | — |
| partition table | `0x50000000`, 1 page | leader | all |
| status page of kernel *k* | `0x50001000 + k*0x1000` | *k* | all |
| ring *s*→*d*, producer part | see section 2 | *s* | *d* |
| ring *s*→*d*, consumer page | see section 2 | *d* | *s* |
| time snapshot slots | `0x50100000`–`0x50500000` | time | all |
| graph snapshot slots | `0x50500000`–`0x50900000` | graph | all |
| image store | `0x51000000`–`0x54000000` | leader at cold boot | all |

Inside every partition the first megabyte is reserved for the handoff
contract (section 4): identity page tables built by the starter at offset 0,
boot stacks at `PART_STACKS_OFFSET`, the boot info page at
`PART_BOOTINFO_OFFSET`, and a scratch area at `PART_SCRATCH_OFFSET` that the
kernel lends to the handoff code when it calls it. The kernel image is linked
at `base + PART_IMAGE_OFFSET`.

Before writing or changing the table the leader checks it for overlaps: no
APIC ID in two partitions, no two partition memory ranges intersecting, no
shared region intersecting a partition, no device in two partitions. A table
that fails the check is not written. The table carries `crc` (CRC32C of the
whole page with the field zeroed) and `change` (incremented on every change).
At milestone 0 the leader is `time` and the successor is `graph`. The
successor keeps a private copy of the table; after a takeover it becomes the
leader and writes the table itself, and the restarted kernel becomes the
successor.

The image store keeps pristine copies of the ELF images that may be started
in a partition (`time` gen 1, `graph` gen 1, `graph` gen 2),
described by `so_image` entries of the table. Restarts always copy from the
store, never from a running partition.

## 2. Letters

Every ordered pair of kernels (*s*, *d*) has one ring at
`RING_BASE + (s*3 + d) * RING_STRIDE`:

- page `RING_HDR_OFFSET`: `so_ring_header`, written by the sender;
- `RING_DATA_SIZE` bytes at `RING_DATA_OFFSET`: letter records, written by the sender;
- page `RING_CONS_OFFSET`: `so_ring_consumer`, written by the receiver.

The sender maps its producer pages writable and the consumer page read-only;
the receiver maps the producer pages read-only and its consumer page
writable; the third kernel maps nothing of the ring.

A letter is a 32-byte `so_letter` header followed by `payload_len` opaque
bytes, `payload_len <= LETTER_MAX_PAYLOAD` (4096). The record occupies
`align_up(32 + payload_len, 64)` bytes of the data area; positions are
monotonic byte counters within an epoch, and a record may wrap around the end
of the data area (copy in two parts). `kind` separates traffic classes:
`LETTER_KIND_SYSTEM` (heartbeat, handoff notices, tests) and
`LETTER_KIND_PROTOCOL` (the kernel protocol; the payload is opaque to the
transport, so protocol letters need no format change). A `TYPE_DATA` payload
is `DATA_PAYLOAD` bytes where byte *i* equals `(seq + i) mod 256`; a
`TYPE_STREAM` payload is a little-endian u64 counter. `type` is meaningful
for system letters only. `crc` is CRC32C (Castagnoli, reflected polynomial
`0x82F63B78`, initial value and final xor `0xFFFFFFFF`) over the header with
`crc` set to zero, followed by the payload bytes.

The sender publishes a letter by writing the record and then storing the new
`head` (release). It writes only when `head + record_size - consumer.tail <=
RING_DATA_SIZE`. Sequence numbers `seq` start at 1 and grow by one per letter
on the ring; they survive resets and restarts of either side because the
sender keeps `next_seq` in its header and the receiver keeps `last_seq` in its
consumer page. After writing, the sender sends a fixed IPI with vector
`VEC_LETTER` to the receiver's `wake_apic` (partition table).

**Full ring.** A sender that finds no space does not spin and does not drop
the letter: it keeps the letter queued, increments `full_events`, sets
`waiting = 1` in its header, checks the space once more (so that a receiver
which drained the ring in between is not missed) and goes back to its other
work. A receiver that consumed at least one letter and sees `waiting != 0`
increments `space_notices` in its consumer page and sends a fixed IPI with
vector `VEC_LETTER` to the sender's `wake_apic`. The sender, on any wake-up
where `space_notices` changed, clears `waiting` and retries. `TYPE_DATA`
letters carry `DATA_PAYLOAD` (192) bytes, so the 1000 data letters of the
acceptance test need four times the ring data area and every ring fills up
during that test.

The receiver checks, for every letter: `version == LETTER_VERSION`, `src` and
`dst` match the ring, `payload_len <= LETTER_MAX_PAYLOAD`, the CRC, and `seq ==
last_seq + 1`. The first letter of a new epoch may skip ahead (`seq >
last_seq`); the skipped count is reported as lost.

**Reset protocol.** A receiver that sees a failed check treats the ring as
corrupted:

1. it stops reading, stores the bad epoch in `consumer.reset_req`, sends a
   `TYPE_CORRUPT` letter (payload `so_corrupt_report`) to the third kernel over
   its own ring to that kernel, and wakes the sender with `VEC_LETTER`; while
   the third partition is empty the report goes to the sender itself over the
   reverse ring, which is still a different ring from the corrupted one;
2. the sender, when `consumer.reset_req == header.epoch`, clears the data
   area, sets `head = 0`, `reset_ack = epoch`, and stores `epoch + 1` last;
3. the receiver, on seeing `header.epoch != consumer.epoch`, sets `tail = 0`,
   `epoch = header.epoch`, `reset_req = 0`, increments `resets`, and resumes.

A sender that restarts (a new generation, or a replay of `time`) keeps its
persisting header: `head`, `epoch` and `next_seq` survive in shared memory,
so letters already published are delivered and no sequence number repeats.
A header without `RING_MAGIC` is initialised with epoch 1 and `next_seq` 1.
A receiver that restarts keeps its consumer page in the same way. After a
resync (step 3) the receiver sets `CONS_F_RESYNC` in `flags`; the next letter
may skip sequence numbers, and the flag is cleared by it.

## 3. Heartbeat and silence

Every kernel, once a second, increments `beat` in its own status page and
sends a `TYPE_HEARTBEAT` letter (payload `so_heartbeat`) to each other kernel.
The heartbeat carries the sender's view: bit *k* of `hears` is set when the
sender has seen kernel *k* alive within the last `SILENCE_BEATS` seconds.

A kernel P is **silent** for observer O when O has missed `SILENCE_BEATS`
beats of P on both paths: no heartbeat letter from P and no change of P's
status page `beat` word for `SILENCE_BEATS` seconds, and the third kernel Q
does not hear P either (bit P of Q's latest `hears` is clear). If Q is itself
silent for O, O decides alone. While the third partition is `PART_EMPTY`
there is no Q, and the confirmation step is skipped: O decides on its own
two paths. This exception exists only for the empty partition; once a third
kernel runs, its confirmation is required again.

## 4. Handoff code

`shared/handoff/` is the only code allowed to send INIT and SIPI, to write
IA32_APIC_BASE, and to touch the interrupt command register. It is built once
into a position-independent flat blob (`build/handoff.bin`); every kernel
embeds the same bytes in its `.handoff` section, and `shared/handoff/ACCEPTED`
holds the SHA-256 of the accepted blob. Kernels call it through a table of
8-byte entries at the start of the blob (`HANDOFF_FN_*` offsets), System V
AMD64 ABI, interrupts may be on at entry (the blob saves and restores
RFLAGS). The blob has no writable data.

| Entry | Signature | Purpose |
|---|---|---|
| `LAPIC_ENABLE` | `void(void)` | software-enable the local APIC of this CPU |
| `LAPIC_ID` | `u32(void)` | APIC ID of this CPU |
| `LAPIC_EOI` | `void(void)` | end of interrupt |
| `LAPIC_TIMER` | `void(u32 vector, u32 count, u32 periodic)` | start the timer, divide by 16; bit 16 of `vector` masks it |
| `LAPIC_TIMER_COUNT` | `u32(void)` | current count |
| `SEND_IPI` | `i32(u32 apic, u32 vector)` | fixed IPI, vector 0x20..0xFF only |
| `STOP_CPUS` | `i32(const so_handoff_req*)` | INIT to the CPUs of a partition |
| `START_PARTITION` | `i32(const so_handoff_req*)` | copy image, trampoline, INIT-SIPI-SIPI |

`START_PARTITION` switches to identity page tables it builds in the caller's
scratch area, copies the ELF image (`PT_LOAD` segments only, which must lie
inside the target partition above `PART_IMAGE_OFFSET`) unless
`HANDOFF_F_NO_COPY` is set, builds identity page tables for the target at
offset 0 of the target partition, writes `so_bootinfo`, copies the trampoline
to the target's low page and patches it, then sends INIT, SIPI, SIPI to each
CPU of the request. The CPU named `bsp_apic` does not wait for SIPI after
INIT; for it the code also writes the warm-reset vector (`0x40:0x67`) and
CMOS shutdown code `0x0A`, so the firmware jumps to the trampoline (Intel
MultiProcessor Specification, section B.4). `STOP_CPUS` does the same with a
`cli; hlt` park stub instead of the trampoline, so a stopped BSP never runs
the firmware's reboot path. Both calls also send the BSP one SIPI after its
INIT: the BSP ignores SIPI, but QEMU under TCG acts on the INIT of a CPU
halted with interrupts off only when such a wake-up arrives.
`START_PARTITION` waits up to 10 s for every CPU of the request to reach the
trampoline and returns how many did.

**Entry contract.** A started CPU enters the ELF entry point in 64-bit mode,
interrupts disabled, identity paging over the first 4 GiB, `rsp` at the top
of its 16 KiB boot stack, `rdi` = pointer to `so_bootinfo`, `rsi` = CPU slot
(index in `apic_ids`), `rdx` = APIC ID. The GDT in use lives in the low page
and must be replaced by the kernel before it starts other work.

## 5. Joining kernel

A kernel that takes the empty third partition (the Amae kernel) joins
without any format change. It must:

1. Be an ELF64 image (x86-64) whose `PT_LOAD` segments lie in its partition
   at or above `TABLE_BASE + PART_IMAGE_OFFSET`, with the entry point in the
   same range. The leader puts it in the image store and starts it with
   `START_PARTITION`; its partition record changes from `PART_EMPTY` to
   `PART_RUNNING`.
2. Accept the entry state of section 4: 64-bit mode, identity paging over
   4 GiB, interrupts off, `rdi` = `so_bootinfo`, `rsi` = CPU slot, `rdx` =
   APIC ID; load its own GDT and IDT and build its own page tables from the
   regions of the partition table (`bootinfo.ptable`, the record
   `parts[KERNEL_TABLE]` for itself).
3. Use only COM3 (`COM_TABLE`) and the CPUs `parts[2].apic_ids`; take letter
   wake-ups on `parts[2].wake_apic` with `VEC_LETTER`.
4. Initialise its status page at `STATUS_BASE + 2 * 0x1000` and the
   producer headers of its rings 2→0 and 2→1 (`RING_BASE + (2*3 + d) *
   RING_STRIDE`), and read rings 0→2 and 1→2 (`RING_BASE + (s*3 + 2) *
   RING_STRIDE`) with the checks and the reset protocol of section 2.
5. Send heartbeats with its `hears` view once a second, confirm silence
   for the successor (section 3), and send `TYPE_BOOT` to the other kernels
   after start.
6. Call privileged operations only through the embedded handoff blob,
   byte-identical to `shared/handoff/ACCEPTED` (invariant 2).

## 6. Module events

Interface version 1 is the event ABI agreed in `docs/briefs/m05-events.md`.
All integers are little-endian. Events and their fields have **4-byte**, not
8-byte, alignment; u64 fields may start at an address divisible by 4 only.
The generator's `struct name align 4` notation specifies this wire alignment
explicitly. No machine pointer occurs in an event. An event is exactly its
16-byte `so_event` header followed by the body below, without trailing bytes.
`flags` must be zero. `time_ns` is the only clock available to a module:
kernel monotonic nanoseconds, or logical journal nanoseconds on time.

A string is `so_event_string` (u32 length), followed by exactly length bytes
and zero padding to the next multiple of four. Strings are byte sequences,
not NUL-terminated text. A vector is a u32 count followed by that many
elements. Decoders check every length and addition against the event length
before reading; unknown kinds, nonzero flags and invalid lengths are errors.

| Kind | Body, in order |
|---|---|
| `EVENT_START` (1) | `so_event_start_prefix`; argument strings; `so_event_start_tail`; environment string pairs |
| `EVENT_LETTER` (2) | `so_event_letter`; payload bytes and string padding |
| `EVENT_SPACE` (3) | `so_event_space` |
| `EVENT_TIMER` (4) | `so_event_timer` |
| `EVENT_ANSWER` (5) | `so_event_answer`; answer bytes and string padding |
| `EVENT_PRESENCE` (6) | `so_event_presence` |
| `EVENT_CONTINUE` (7) | no body |

The start prefix contains interface version and argument count. Its tail
starts immediately after the last padded argument and contains run count,
round budget (default 10000), memory limit in 64-KiB pages, absence period
(5000000000 ns), seed, wall-clock base, and environment pair count. Each pair
is a name string then a value string. The host supplies `AMAE_CLOCK`,
`AMAE_FATE` and `AMAE_DETERMINISTIC`. Unknown interface versions are refused
before starting the module. The memory limit bounds both initial memory and
subsequent growth; migration retains this original limit. Continue carries
no budget: the start event supplies it. Presence state is 0 absent or 1 back,
derived by the host from heartbeat observations. Letter payloads are at most
4096 bytes; letter kind 1 is Amae. Instance IDs are u32; milestone 0.5 uses
the kernel IDs for the single instance hosted by each kernel.

Required exports: `memory`, `amae_init()->i32`, `amae_alloc(i32)->i32`, and
`amae_step(i32,i32)->i32`. The host allocates the event buffer through
`amae_alloc`, checks the returned unsigned address and complete length against
linear memory, copies the event, and calls `amae_step`. Return 0 means all
souls wait; 1 requests another continue event; 2..255 are errors (3 is stack
drift); 256 plus an exit code terminates the instance. The module checks its
own stack pointer at call boundaries. Its only mutable global is that stack
pointer, restored to its initial value between calls. Application state lives
in linear memory, so a snapshot contains memory and its size, not Wasm globals
or engine-specific stacks. Engine instruction conformance modules need not
be migratable Amae applications.

Only these function imports from `amae` are permitted; all unspecified
scalars below are i32, pointers are offsets in linear memory:

| Import | Signature and result |
|---|---|
| `letter_send` | `(to, kind, ptr, len)->i32`: 1 sent, 0 full, negative error; a space event follows a full result |
| `timer_set` | `(deadline_ns:i64)->i32`: 0 armed, negative error; timer event carries the original deadline |
| `lineage_read` | `(request, generation)->i32`: 0 accepted, negative error |
| `lineage_write` | `(request, ptr, len)->i32`: 0 accepted, negative error |
| `slot_stop` | `(request, slot)->i32`: 0 accepted, negative error |
| `slot_start` | `(request, slot, generation)->i32`: 0 accepted, negative error |
| `console` | `(stream, ptr, len)->void`: stream 1 says, 2 complains, 3 logs |

Lineage/slot operations are asynchronous. Accepted requests remain host debt
until an answer event with the same request ID is delivered. At milestone 0.5
their answer string is four bytes: the little-endian signed status -38
(`AMAE_ENOSYS`, not available yet). This is a real queued answer, never an
immediate synthetic answer inside the module. Outstanding request IDs must
be unique. Negative import errors -22 (invalid argument), -12 (no memory)
and -11 (queue capacity) do not accept a request. Armed timers, unanswered
requests and undelivered letters move with the memory snapshot. Each accepted
debt is consumed exactly once by its corresponding step; a snapshot is taken
only between steps and includes the resulting host debt.

Writable mappings outside a private partition are restricted to shared regions
for which the partition table names the kernel as writer (`KERNEL_ALL` grants
each kernel write permission). Other readers map read-only. The partition
table itself follows its current leader writer rule. No other page outside
the partition is writable. Acceptance checks the permissions declared by the
table, including status, producer/consumer ring pages and context.

## 7. Module snapshots

The context area contains two alternating 2-MiB snapshot slots per running
kernel. Its two halves are separate partition-table regions, each with one
writer. Peers read those regions read-only. A slot begins with `so_snapshot`,
followed immediately by `so_module_debt`, then all linear-memory bytes. Unused
slot bytes are not part of the snapshot. `module_id` identifies an exact binary
in the boot-image registry (FNV-1a-64 of its bytes); an unknown binary is refused
before restore. Engine pointers, stacks and compiled code never cross.
`launch_mode` is acceptance orchestration metadata: 0 uninterrupted, 1 planned
moves, 2 successor exercise.

`sequence` is the publication word. The writer clears it before reusing its
older slot, copies the complete body, writes the header and checksum, and
publishes a nonzero increasing sequence with release ordering. Readers acquire
the sequence before and after copying and reject a changed sequence or bad
checksum. The other slot remains valid if the writer halts during publication.
The checksum is FNV-1a-64 over the debt and memory bytes. It detects torn or
damaged transport; acceptance additionally hashes complete memory on the host.

`phase` is 1 for a checkpoint owned by `source`, 2 for a transfer to `target`,
and 3 for a completed run. A transfer is published only between steps, after
which its source executes no further steps. The recipient restores the memory
size, memory and debt before its next step, without calling `amae_init` on the
restored state. The successor may claim the last committed checkpoint only
after stopping the source CPUs through the existing handoff protocol. The
resumed source observes the newer recipient publication and does not duplicate
the program. Loss after a halt is bounded by work since the last committed
checkpoint; a transfer has no such loss.

The debt layout contains no machine pointers. Counts delimit the live prefixes
of its queues; timers hold absolute event-clock deadlines, requests retain
their IDs, and letters retain their peer, kind and payload. Completion removes
debt only after its event step succeeds. The maximum accepted memory quota for
this transport is the slot size minus its header and debt, rounded down to
WebAssembly pages; a larger launch is refused before executing the module.

## 8. Constants and layouts

```selfos-spec
const SPEC_VERSION = 1
const AMAE_INTERFACE_VERSION = 1
const AMAE_DEFAULT_BUDGET = 10000
const AMAE_ABSENCE_NS = 5000000000
const AMAE_ENOSYS = 38
const AMAE_EINVAL = 22
const AMAE_ENOMEM = 12
const AMAE_EAGAIN = 11
const AMAE_WAIT = 0
const AMAE_MORE = 1
const AMAE_STACK_DRIFT = 3
const AMAE_EXIT_BASE = 256
const EVENT_START = 1
const EVENT_LETTER = 2
const EVENT_SPACE = 3
const EVENT_TIMER = 4
const EVENT_ANSWER = 5
const EVENT_PRESENCE = 6
const EVENT_CONTINUE = 7
const KERNEL_TIME = 0
const KERNEL_GRAPH = 1
const KERNEL_TABLE = 2
const KERNEL_COUNT = 3
const KERNEL_NONE = 0xFF
const KERNEL_ALL = 0xFE
const CONS_F_RESYNC = 1

const MEM_TOTAL = 0x80000000
const TIME_BASE = 0x01000000
const TIME_SIZE = 0x0F000000
const GRAPH_BASE = 0x10000000
const GRAPH_SIZE = 0x20000000
const TABLE_BASE = 0x30000000
const TABLE_SIZE = 0x20000000
const PART_PT_OFFSET = 0x0
const PART_STACKS_OFFSET = 0x10000
const PART_STACK_SIZE = 0x4000
const PART_MAX_CPUS = 4
const PART_BOOTINFO_OFFSET = 0x20000
const PART_SCRATCH_OFFSET = 0x30000
const PART_SCRATCH_SIZE = 0x8000
const PART_IMAGE_OFFSET = 0x100000

const SHARED_BASE = 0x50000000
const SHARED_SIZE = 0x200000
const PTABLE_ADDR = 0x50000000
const STATUS_BASE = 0x50001000
const RING_BASE = 0x50010000
const RING_STRIDE = 0x14000
const RING_HDR_OFFSET = 0x0
const RING_DATA_OFFSET = 0x1000
const RING_DATA_SIZE = 0x10000
const RING_CONS_OFFSET = 0x11000
const CONTEXT_BASE = 0x50100000
const CONTEXT_SIZE = 0x800000
const SNAPSHOT_SLOT_SIZE = 0x200000
const SNAPSHOT_MAGIC = 0x3150414e53414d41
const SNAPSHOT_CHECKPOINT = 1
const SNAPSHOT_TRANSFER = 2
const SNAPSHOT_DONE = 3
const MODULE_QUEUE = 16
const IMAGES_BASE = 0x51000000
const IMAGES_SIZE = 0x03000000

const TRAMP_BASE = 0x8000
const PARK_PAGE = 0xB000
const WARM_RESET_VECTOR = 0x467
const CMOS_SHUTDOWN_REG = 0x0F
const CMOS_SHUTDOWN_JMP = 0x0A

const COM_TIME = 0x3F8
const COM_GRAPH = 0x2F8
const COM_TABLE = 0x3E8

const VEC_TIMER = 0x20
const VEC_LETTER = 0xF0
const VEC_WAKE = 0xF1
const VEC_SPURIOUS = 0xFF
const TICK_HZ = 10
const SILENCE_BEATS = 5
const DATA_LETTERS = 1000
const DATA_PAYLOAD = 192

const PTABLE_MAGIC = 0x4C42545053464C45
const STATUS_MAGIC = 0x5354415453464C45
const BOOTINFO_MAGIC = 0x544F4F4253464C45
const RING_MAGIC = 0x474E495253464C45
const LETTER_VERSION = 1
const LETTER_HDR_SIZE = 32
const LETTER_ALIGN = 64
const LETTER_MAX_PAYLOAD = 4096
const LETTER_KIND_SYSTEM = 0
const LETTER_KIND_PROTOCOL = 1
const TYPE_DATA = 1
const TYPE_STREAM = 2
const TYPE_HEARTBEAT = 3
const TYPE_CORRUPT = 4
const TYPE_BOOT = 5
const TYPE_TAKEOVER = 6

const CORRUPT_BAD_CRC = 1
const CORRUPT_BAD_SEQ = 2
const CORRUPT_BAD_HEADER = 3

const REGION_PTABLE = 1
const REGION_STATUS = 2
const REGION_RING_PRODUCER = 3
const REGION_RING_CONSUMER = 4
const REGION_CONTEXT = 5
const REGION_IMAGES = 6
const REGION_LOWPAGES = 7
const REGION_LAPIC = 8

const DEV_UART16550 = 1
const DEV_PMTIMER = 2

const PART_STOPPED = 0
const PART_RUNNING = 1
const PART_EMPTY = 2

const BOOT_COLD = 1
const BOOT_BY_LEADER = 2
const BOOT_BY_SUCCESSOR = 3
const BOOT_OWN_AP = 4

const STATE_BOOTING = 1
const STATE_RUNNING = 2
const STATE_REPLAYING = 3
const STATE_HALTED = 4

const HANDOFF_F_NO_COPY = 1
const HANDOFF_FN_LAPIC_ENABLE = 0x00
const HANDOFF_FN_LAPIC_ID = 0x08
const HANDOFF_FN_LAPIC_EOI = 0x10
const HANDOFF_FN_LAPIC_TIMER = 0x18
const HANDOFF_FN_LAPIC_TIMER_COUNT = 0x20
const HANDOFF_FN_SEND_IPI = 0x28
const HANDOFF_FN_STOP_CPUS = 0x30
const HANDOFF_FN_START_PARTITION = 0x38

struct so_module_letter {
  u32 peer
  u32 kind
  u32 length
  u8[4096] bytes
}

struct so_module_request {
  u32 id
  u32 operation
  u32 argument
}

struct so_module_debt {
  u64 now
  u64[16] timers
  u32 timer_count
  u32 request_count
  u32 in_count
  u32 out_count
  u32 more
  u32 blocked_peer
  u32 blocked
  u32 presence_mask
  so_module_request[16] requests
  so_module_letter[16] incoming
  so_module_letter[16] outgoing
}

struct so_snapshot {
  u64 magic
  u64 sequence
  u64 run
  u32 source
  u32 target
  u32 steps
  u32 limit
  u32 memory_bytes
  u32 debt_bytes
  u32 phase
  u32 launch_mode
  u64 checksum
  u64 module_id
}

struct so_event align 4 {
  u32 kind
  u32 flags
  u64 time_ns
}

struct so_event_string align 4 {
  u32 length
}

struct so_event_start_prefix align 4 {
  u32 interface_version
  u32 argument_count
}

struct so_event_start_tail align 4 {
  u32 run_count
  u32 round_budget
  u32 memory_limit_pages
  u64 absence_ns
  u64 seed
  u64 wall_clock_ns
  u32 environment_count
}

struct so_event_letter align 4 {
  u32 sender
  u32 kind
  u32 length
}

struct so_event_space align 4 {
  u32 instance
}

struct so_event_timer align 4 {
  u64 deadline_ns
}

struct so_event_answer align 4 {
  u32 request
  u32 length
}

struct so_event_presence align 4 {
  u32 instance
  u32 state
}

struct so_partition {
  u8 kernel
  u8 state
  u8 ncpus
  u8 wake_apic
  u8[8] apic_ids
  u32 generation
  u32 boots
  u32 pad0
  u64 base
  u64 size
  u16 com_port
  u16 com_irq
  u32 pad1
}

struct so_region {
  u32 type
  u8 writer
  u8 readers
  u8 src
  u8 dst
  u64 base
  u64 size
}

struct so_image {
  u8 kernel
  u8 pad0
  u16 pad1
  u32 generation
  u64 base
  u64 size
  u32 crc
  u32 pad2
}

struct so_device {
  u32 type
  u8 owner
  u8 pad0
  u16 port
  u64 mmio
}

struct so_ptable {
  u64 magic
  u32 spec_version
  u32 crc
  u64 change
  u8 leader
  u8 successor
  u8 bsp_apic
  u8 npart
  u8 nregion
  u8 nimage
  u8 ndevice
  u8 pad0
  u64 lapic_base
  u64 mem_total
  so_partition[3] parts
  so_region[24] regions
  so_image[6] images
  so_device[6] devices
}

struct so_status {
  u64 magic
  u32 kernel
  u32 generation
  u64 beat
  u32 state
  u32 hears
  u64 published_index
  u8[32] published_hash
  u64[3] sent
  u64[3] received
  u64[3] errors
  u64[3] resets
  u64 replay_index
  u8[32] replay_hash
}

struct so_ring_header {
  u64 magic
  u8 src
  u8 dst
  u16 pad0
  u32 epoch
  u64 head
  u64 next_seq
  u32 reset_ack
  u32 waiting
  u64 full_events
}

struct so_ring_consumer {
  u64 tail
  u32 epoch
  u32 reset_req
  u32 flags
  u32 space_notices
  u64 last_seq
  u64 received
  u64 lost
  u64 resets
}

struct so_letter {
  u16 version
  u8 src
  u8 dst
  u8 kind
  u8 pad0
  u16 type
  u32 payload_len
  u32 epoch
  u64 seq
  u32 crc
  u32 sender_gen
}

struct so_heartbeat {
  u64 beat
  u32 hears
  u32 generation
}

struct so_corrupt_report {
  u8 ring_src
  u8 ring_dst
  u8 reason
  u8 pad0
  u32 epoch
  u64 seq
}

struct so_bootinfo {
  u64 magic
  u32 kernel
  u32 generation
  u32 reason
  u32 starter
  u64 ptable
  u64 part_base
  u64 part_size
  u32 ncpus
  u32 pad0
  u32[8] apic_ids
}

struct so_handoff_req {
  u32 kernel
  u32 flags
  u64 part_base
  u64 part_size
  u64 image_addr
  u64 image_size
  u64 entry
  u64 tramp_page
  u64 park_page
  u64 scratch
  u32 pmtimer_port
  u32 bsp_apic
  u32 ncpus
  u32 generation
  u32 reason
  u32 starter
  u32[8] apic_ids
  u64 ptable
}
```
