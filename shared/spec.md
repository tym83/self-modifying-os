# Shared contracts of the kernels (milestones 0 to 1)

The machine is laid out for three kernels: `time` (C), `graph` (Lisp) and a
third kernel that will be written in Amae and joins later (its partition is
called `table` in the constants). In the milestone 0 and 0.5 configurations
the third partition is reserved and empty: its CPUs, memory, serial port and
rings are described in the partition table, but no image runs there. From
milestone 1 an interim kernel runs there until the Amae kernel joins (section
13). The kernels share no code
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

Kernel IDs: `time` = 0, `graph` = 1, `table` (the third partition) = 2. While
the interim kernel of section 13 runs in the third partition, kernel 2 is
called `graph-b` in serial output.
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
| snapshot slots of kernel *k* | `0x50100000 + k*0x400000`, 4 MiB | *k* | all |
| image store | `0x51000000`–`0x54000000` | leader at cold boot | all |
| build mailbox of kernel *k* (section 11) | `0x54000000 + k*0x800000`, 8 MiB | *k* | *k* only |
| registers of the lineage disk (section 9) | PCI BAR of the device | disk owner | disk owner only |

Inside every partition the first megabyte is reserved for the handoff
contract (section 4): identity page tables built by the starter at offset 0,
boot stacks at `PART_STACKS_OFFSET`, the boot info page at
`PART_BOOTINFO_OFFSET`, and a scratch area at `PART_SCRATCH_OFFSET` that the
kernel lends to the handoff code when it calls it. The kernel image is linked
at `base + PART_IMAGE_OFFSET`.

Before writing or changing the table the leader checks it for overlaps: no
APIC ID in two partitions, no two partition memory ranges intersecting, no
shared region intersecting a partition, no device in two partitions. A table
that fails the check is not written. The table carries `crc` (CRC32C over
exactly `sizeof(so_ptable)` bytes from `PTABLE_ADDR`, with the field zeroed;
the rest of the page is not covered) and `change` (incremented on every
change).
At milestone 0 the leader is `time` and the successor is `graph`. The
successor keeps a private copy of the table; after a takeover it becomes the
leader and writes the table itself, and the restarted kernel becomes the
successor.

The image store keeps pristine copies of the ELF images that may be started
in a partition (from the ISO: `time` gen 1, `graph` gen 1, `graph` gen 2; from
the boot disk of section 9: the generation of each kernel that the boot slots
select), described by `so_image` entries of the table. An entry whose `kernel`
is `IMAGE_PROTOCOL` holds the WebAssembly protocol module (section 10) instead
of an ELF image. Restarts always copy from the store, never from a running
partition. A partition whose kernel has an image in the store is started by
the leader at cold boot; a partition without one stays `PART_EMPTY`.

Devices are listed in `devices[]` with an owner. A 16550 port belongs to its
partition, the PM timer to all kernels. `DEV_VIRTIO_BLK` is the lineage disk
of section 9: `port` holds its PCI address (bus << 8 | device << 3 |
function), `mmio` the physical base of the BAR that holds its virtio
structures, and `owner` the kernel allowed to drive it, which is always the
current leader. `DEV_RESET` is the ACPI reset register taken from the FADT
(`port` the I/O port, `mmio` the value to write); every kernel may use it, and
only for the machine rollback of section 9.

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
where `space_notices` changed, clears `waiting` and retries. This applies to
every letter, system letters included: a heartbeat, report or machine request
that meets a full ring stays queued in the sender and is sent after the space
signal, never dropped. `TYPE_DATA`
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
   its own ring to that kernel, and wakes the sender with `VEC_LETTER`; whenever
   the third kernel is not `PART_RUNNING` in the partition table (empty or
   stopped) or is silent for the receiver (section 3), the report goes to the
   sender itself over the reverse ring, which is still a different ring from
   the corrupted one;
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
sends a `TYPE_HEARTBEAT` letter (payload `so_heartbeat`) to each other running
kernel. The `beat` word is advanced from the timer interrupt, so that a long
module step does not silence the kernel, but only while the kernel's main
loop is making progress: the loop records the timer tick at which it last
performed its heartbeat step (the once-a-second step that sends the
heartbeat letters; a letter that the ring retains because it is full counts
as sent), and the interrupt advances `beat` only when that record is at most
`WEDGE_TICKS` ticks old. Draining a mailbox or a queue does not count. The
heartbeat step itself runs every `TICK_HZ` ticks, so `WEDGE_TICKS` is one and
a half seconds, which leaves room for scheduling jitter. A main loop wedged
with interrupts enabled therefore falls silent on both paths. After start every kernel sends `TYPE_BOOT` to every running
peer.
The heartbeat carries the sender's view: bit *k* of `hears` is set when the
sender has seen kernel *k* alive within the last `SILENCE_BEATS` seconds.

A kernel P is **silent** for observer O when O has missed `SILENCE_BEATS`
beats of P on both paths: no heartbeat letter from P and no change of P's
status page `beat` word for `SILENCE_BEATS` seconds, and the third kernel Q
does not hear P either (bit P of Q's latest `hears` is clear). Q's view counts
only while Q is `PART_RUNNING` and itself heard by O within `SILENCE_BEATS`
seconds; a stale view of a silent or stopped Q is never used. If Q is not
running or is silent for O, O decides alone on its own two paths.

The successor that relieves a silent leader keeps its own heartbeat and rings
serviced while it stops and restarts the leader: the graph kernel performs the
handoff calls on its second CPU, while the first CPU keeps injecting clock
ticks and sending letters.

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

A kernel that takes the empty third partition (the Amae kernel, and until
then the interim `graph-b` of section 13) joins without any format change. It
must:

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
5. Send heartbeats with its `hears` view once a second to every running
   kernel, confirm silence for the successor (section 3), and send
   `TYPE_BOOT` to every running kernel after start.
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
`AMAE_FATE` and `AMAE_DETERMINISTIC`. A host offers only interface versions
it implements. A module that receives a start event with an interface version
it does not know returns 4 (`AMAE_UNSUPPORTED_VERSION`) from that `amae_step`,
and the host treats the instance as failed to start. The memory limit bounds both initial memory and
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
drift, 4 an unsupported interface version in the start event, 5 an event out
of order: any event before the start event, a second start event, or an event
after the instance ended, 6 a fault inside the module: a trap of the runtime
such as exhausted memory, which leaves the instance unusable); 256 plus an
exit code terminates the instance. A host treats 5 as its own fault and 6 as
the module's; after either it delivers nothing more to that instance.

A host delivers one event per `amae_step`, in this normative order. The start
event comes first and alone. After it, among the pending events, the host
delivers answers first, then letters, space, presence, due timers, and
continue last. Within one kind the oldest goes first: answers and letters in
arrival order, presence changes by instance ID, due timers by earliest
deadline. Due timers come after the other kinds because a module that keeps
re-arming a short timer would otherwise starve its own letters. A space event
is owed from the moment `letter_send` returns 0; the host clears that debt
before delivering the space event, so a send refused again inside the space
step earns the next space event. The module checks its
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
until an answer event with the same request ID is delivered. A host that has
no lineage store (the ISO configurations of milestones 0 and 0.5, and the
conformance host) answers with the four-byte little-endian status -38
(`AMAE_ENOSYS`, not available). A host on the boot disk of section 9 carries
out the request as section 10 describes and answers with its result. Either
way the answer is a real queued answer, never an immediate synthetic answer
inside the module. Outstanding request IDs must be unique. Import errors are
exactly these: -22 (`AMAE_EINVAL`: invalid argument, including a pointer and
length outside linear memory, a letter kind other than 1, an oversized letter
or a console stream outside 1..3), -12 (`AMAE_ENOMEM`) and -11 (`AMAE_EAGAIN`:
queue capacity). None of them accepts a request; no other negative code is
returned by an import. Armed timers, unanswered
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

The context area contains two alternating 2-MiB snapshot slots for each of
the three partitions. Each pair is a separate partition-table region with one
writer, the kernel of that partition. Peers read those regions read-only. A
transfer names its target by kernel ID; the migration exercise sends to the
next `PART_RUNNING` partition after the source in kernel-ID order. A slot begins with `so_snapshot`,
followed immediately by `so_module_debt`, then all linear-memory bytes. Unused
slot bytes are not part of the snapshot. `module_id` identifies an exact binary
in the boot-image registry (FNV-1a-64 of its bytes); an unknown binary is refused
before restore. Engine pointers, stacks and compiled code never cross.
`launch_mode` is acceptance orchestration metadata: 0 uninterrupted, 1 planned
moves, 2 successor exercise.

`sequence` is the publication word. The writer clears it before reusing its
older slot, copies the complete body, writes the header and checksum, and
publishes a nonzero increasing sequence with release ordering. Readers acquire
the sequence, copy the header, debt and memory into private memory, compute
the checksum over the private copy and acquire the sequence again; a changed
sequence or a bad checksum discards the copy, and the reader retries up to
three times before it reports the slot as unreadable. The other slot remains valid if the writer halts during publication.
The checksum is FNV-1a-64 over the debt and memory bytes. It detects torn or
damaged transport; acceptance additionally hashes complete memory on the host.

`phase` is 1 for a checkpoint owned by `source`, 2 for a transfer to `target`,
and 3 for a completed run. A transfer is published only between steps, after
which its source executes no further steps. The recipient restores the memory
size, memory and debt before its next step, without calling `amae_init` on the
restored state. The successor may claim the last committed checkpoint only
after `STOP_CPUS` has returned success for the source; if the stop fails, it
reports the failure and claims nothing. The
resumed source observes the newer recipient publication and does not duplicate
the program. Loss after a halt is bounded by work since the last committed
checkpoint; a transfer has no such loss.

The debt layout contains no machine pointers. Counts delimit the live prefixes
of its queues; timers hold absolute event-clock deadlines, requests retain
their IDs, and letters retain their peer, kind and payload. Completion removes
debt only after its event step succeeds. The maximum accepted memory quota for
this transport is the slot size minus its header and debt, rounded down to
WebAssembly pages; a larger launch is refused before executing the module.

## 8. Boot from the UEFI disk (milestone 1)

From milestone 1 the machine boots through UEFI (OVMF in QEMU) from two
disks. The boot disk carries a GPT and an EFI system partition with two
copies of our loader, `\EFI\SELFOS\LOADA.EFI` (current) and
`\EFI\SELFOS\LOADB.EFI` (previous), plus `\EFI\BOOT\BOOTX64.EFI`, a copy of
the current loader for the first boot. On every start the loader makes sure
that the firmware variables `Boot5341` (copy A) and `Boot5342` (copy B) exist
and that `BootOrder` begins with them in that order, so that the firmware
starts copy B when copy A does not start. These variables are the only EFI
variables any of our code writes. The loader is rebuilt with the lead
kernel's generation; the ISO path of milestones 0 and 0.5 is unchanged.

The loader decides nothing. It reads the lineage disk (section 9) through the
firmware's block I/O protocol, finds the active lead cell and, per kernel, the
active slot cell, and loads per kernel the image that the cells select: the
active slot, or the other slot when the cell carries `probation` or
`rollback`. It checks the SHA-256 of every image against its slot header and
falls back to the other slot on a mismatch, reporting it on the firmware
console. It also loads the protocol module (section 10) when the disk has
one. It then builds a multiboot2 information structure (memory map converted
from the UEFI map, the ACPI 2.0 RSDP, one module tag per image), exits boot
services and enters time's multiboot2 entry in 32-bit protected mode, as a
multiboot2 loader would. Module strings: `image <kernel> <generation>` with
kernel `time`, `graph` or `graphb`; `protocol`; and one module whose string
is `lead <leader> <standby>` and whose bytes are the 512-byte disk state the
loader acted on (`so_boot_state`).

On this path the bootstrap CPU is never part of a partition: an INIT to it
would run the firmware's reset path, which UEFI firmware does not hand back to
the warm-reset vector. Time's cold-boot code runs on the bootstrap CPU, builds
the partition table from the remaining six CPUs (time, graph and the third
partition get two each, in MADT order), starts its own first CPU with
`BOOT_COLD` through the handoff code and parks the bootstrap CPU with
interrupts off. The leader and successor named by the lead cell become
`leader` and `successor` of the table; the leader owns the lineage disk.

The stand runs this configuration as `qemu-system-x86_64 -machine q35 -m 2G
-smp 7` (the ICH9 chipset, whose FADT names the reset register that the
machine rollback of section 9 needs; QEMU's i440FX FADT names none) with OVMF (`OVMF_CODE_4M.fd`, a copy of `OVMF_VARS_4M.fd`, and
`-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=0` so that every PCI BAR lies
below 4 GiB), the boot disk on the chipset's AHCI controller and the lineage disk as
`virtio-blk-pci,disable-legacy=on`. Seven CPUs give the parked bootstrap CPU
plus two per partition. Guest RAM is a shared `memory-backend-file` when the
build service of section 11 runs. The loader copies the ELF segments of time
only after `ExitBootServices`, because the firmware keeps boot-services data
in the range time is linked at; before exiting it checks that every target
range is free memory in the UEFI map once boot services are gone.

## 9. The lineage disk

The lineage disk is a virtio-blk device (virtio 1.0, modern PCI transport
only) with 512-byte sectors and no file system. Only its owner, the current
leader, drives it; every other kernel reaches it through machine requests
(section 10). A new owner resets the device before it sets up its own queue,
so no request of a previous owner can complete into memory it no longer owns.
The owner uses one virtqueue (queue 0) and polls the used ring; a write is
followed by a `VIRTIO_BLK_T_FLUSH` before it counts as done. The device's
`DEVICE` region (BAR memory, mapped uncached) is listed with every kernel as
reader, because ownership moves with the lead; only the current owner maps it
writable and touches it. A standby that takes over the machine opens the disk
as its new owner, verifies the chain and appends a `LEAD` record.

| Sectors | Content |
|---|---|
| `DISK_HEADER_LBA` | `so_disk_header` |
| `DISK_LEAD_LBA`, `+1` | two lead cells (`so_lead_cell`) |
| `DISK_CELL_LBA + 2k`, `+1` | two slot cells of kernel *k* (`so_slot_cell`) |
| `DISK_SLOT_LBA + (2k + s) * DISK_SLOT_SECTORS` | slot *s* of kernel *k*: `so_slot_header` sector, then the image |
| `DISK_PROTOCOL_LBA` | `so_slot_header` of the protocol module, then its bytes |
| `DISK_LINEAGE_LBA + i * 4` | lineage record *i* (`so_lineage_record`, 2048 bytes) |

**Two-cell writes.** A cell pair holds two copies. A cell is valid when its
magic matches and `crc` (CRC32C of the cell with the field zeroed) is right;
the active cell is the valid one with the larger `sequence`. A change writes
the other cell with `sequence + 1` in a single sector write and flushes. A
power cut at any moment leaves either the old or the new cell active. A slot
change first writes the slot header and image into the inactive slot and
flushes, and only then writes the cell that points to it. Lead cells name the
leader and the successor of the last accepted state and are rewritten on
every lead change. A slot cell names the active slot and carries two marks:
`probation` (the active slot holds a generation that has not passed
probation) and `rollback` (start the other slot). The loader honours both
marks by starting the other slot; the owner clears them after boot (see
below).

**Lineage records.** Lineage is one append-only chain of 2048-byte records.
Record *i* is valid when its magic and version match, `index == i`,
`prev_hash` equals the `hash` of record *i - 1* (zeros for record 0) and
`hash` is the SHA-256 of the first `LINEAGE_HASHED` bytes. The chain is the
longest prefix of valid records; a torn or damaged record ends it, and the
host oracle (`tools/lineage.py verify`) reports where. Writing a record is one
four-sector write followed by a flush; it is committed when its hash
verifies, so a power cut leaves the record either absent or whole.

Per-kernel generations form chains inside this chain: every `GENESIS` and
accepted `DECISION` record carries the subject kernel and generation, and the
interim third kernel has its own generations (section 13). Every record also
carries a summary that the owner computes from its predecessor and the record
itself, so the current state is read from the head alone:

- `sum_round`, `sum_open`: the number of the latest round and whether it is
  still open (has no decision);
- `sum_target`, `sum_author`, `sum_witness`: the roles of that round;
- `sum_leader`, `sum_standby`: the lead roles;
- `sum_generation[k]`: the generation kernel *k* is meant to run.

The current round number and roles are therefore computed from the lineage
alone (Amae review requirement 3). Record kinds and the owner's rules:

| Kind | Written by | Rule checked by the owner before appending |
|---|---|---|
| `GENESIS` | the installer, records 0..3 | kernel *k* gets generation 1; a `GENESIS` with `kernel == IMAGE_PROTOCOL` records the protocol module (its SHA-256 in `image_hash`), which the leader checks before it instantiates the module |
| `ROUND` | protocol | no open round; `round == sum_round + 1`; target, author and witness are three different kernels |
| `BUILD` | kernel machinery on a protocol request | the round is open; `kernel` is its target; the writer is its author (`decision` 1) or witness (`decision` 2) |
| `CHECK` | kernel machinery on a protocol request | the round is open; the writer is its witness; `decision` 1 pass, 2 reject |
| `DECISION` | protocol | the round is open; `round`, target, author and witness match it; the writer is its author or witness; for `accept`, `generation == sum_generation[target] + 1`, and the round already holds an author `BUILD` and a witness `BUILD` with this record's source and image hashes and a passing witness `CHECK` of that image |
| `PROBATION` | protocol, or the owner after boot | `decision` 1 (passed): `generation == sum_generation[kernel]`; 2 (rolled back): `generation` is a generation of `kernel` that a `GENESIS` or accepted `DECISION` record names |
| `LEAD` | kernel machinery on a lead change (`author` is the new leader, `witness` the new standby), or the protocol of the leader for a planned switch | leader and standby are different kernels; a protocol `LEAD` comes only from the current leader, never while a round is open, and names a new leader other than itself |
| `TASK` | the user, through the installer or the stand | a task for rounds: `kernel` is the mask of kernels it may target (bit *k* for kernel *k*), `task_class` its class, `reason` its parameters as JSON (`patch`, `class`, `limit` in seconds per step, `probation` in seconds); never from the protocol |

Accepting a new generation therefore takes two different unchanged kernels,
while restoring an accepted one (`PROBATION` rolled back) takes one (Amae
review requirement 5).

**The round decision is a compare-and-swap.** A protocol record carries the
`index` at which it must land and the `prev_hash` it expects there. The owner
appends it only when `index` equals the chain length and `prev_hash` equals
the head's hash; otherwise it answers `LINEAGE_ECONFLICT` and writes nothing.
A planned lead switch (design section 6.6) is a `LEAD` record the leader's
protocol writes: the owner appends it, writes the lead cell, closes the disk,
and hands the partition table to the new leader (`leader` and `successor`
set, sealed). The new leader sees itself named in the table, takes write
access to the table, opens the disk as its owner and serves the requests from
then on; requests forwarded to the old owner meanwhile are answered with
`LINEAGE_EIO` and asked again by the protocol.
Requests are served one at a time by the single owner, so of two decisions for
one round, prepared against the same head, exactly one lands (Amae review
requirement 1). Machinery records (`BUILD`, `CHECK`, `LEAD`, the owner's
`PROBATION`) are appended at the current head without an expected index.

**After boot** the owner compares, per kernel, the generation that runs with
`sum_generation`; when the loader started another slot because of a mark, the
owner writes the slot cell without marks for the slot that runs and appends a
`PROBATION` record (rolled back, reason `boot`). A `PROBATION` passed record
clears the `probation` mark of that kernel's cell.

**Machine rollback.** When stopping a partition through INIT is not enough
(the protocol asks for it with `slot_stop(request, kernel | SLOT_RESET)`), the
owner writes the `rollback` mark into the kernel's slot cell with a two-cell
write, flushes, and writes the `DEV_RESET` value to the ACPI reset register.
The chipset resets the whole machine; the loader then starts the other slot.

## 10. Machine requests and the protocol module

On a host with a lineage disk every kernel runs the protocol module: the
WebAssembly module in the image store entry `IMAGE_PROTOCOL`, instantiated at
kernel start with the arguments `protocol` and the kernel ID in decimal, a
memory limit of `PROTOCOL_PAGES` pages and the default round budget. The
protocol module is the only module that receives answers from the machinery
below. Its letters are `LETTER_KIND_PROTOCOL` letters on the rings, addressed
by kernel ID; a letter the ring cannot take stays in the host's outgoing queue
until the ring has room, and `letter_send` returns 0 only when that queue
itself is full.

The four asynchronous imports are machine requests. `lineage_read`,
`lineage_write` with a protocol record, `slot_stop` and `slot_start` are
carried out by the disk owner. A kernel that is not the owner sends the
request as a `TYPE_MACHINE_REQ` letter (`so_machine_header` followed by the
request bytes) to the owner and turns the owner's `TYPE_MACHINE_ANS` letter
(the same header followed by the answer bytes) into the answer event. The time
kernel journals both letters like any other input, so replay reproduces every
answer the module saw; when time itself is the owner, its machinery's answer
is journalled as a `J_ANSWER` entry before the module sees it. Graph runs the
machinery in its C side, called from Lisp through `wasm-work` operations
16..22 (open, tick, take an outgoing letter, deliver a letter, sent,
requeue, take the lead). `lineage_write` with a `BUILD` or `CHECK` record is
carried out by the requesting kernel itself through its own build mailbox
(section 11); the kernel then appends the completed record through the owner.

| Import | Request | Answer bytes (little-endian) |
|---|---|---|
| `lineage_read(request, index)` | record `index`, or the head for `LINEAGE_HEAD` | `i32 status`, then the 2048-byte record when the status is 0 |
| `lineage_write(request, ptr, 2048)` | append the record at `ptr` | `i32 status`, `u32 index`, 32-byte record hash |
| `slot_stop(request, kernel)` | stop the partition of `kernel` with INIT through the handoff code; with `SLOT_RESET` set in the argument, the machine rollback of section 9 | `i32 status`, `u32 CPUs stopped` |
| `slot_start(request, kernel, generation)` | start `generation` of `kernel` from its slot | `i32 status`, `u32 CPUs started` |

A protocol record names its kind, round, subject kernel and generation,
author, witness, decision, task class, reason and the opaque scars and trust
bytes; the owner fills in `magic`, `version`, `writer` (the kernel that sent
the request), the summary and `hash`. For a `BUILD` request the module gives
the target's current source hash in `source_hash` and the name of the
candidate change in `reason` (author), or the candidate's source hash with an
empty `reason` (witness); the kernel fills in the source and image hashes, the
image size and `tool_hash` (the builder's identity) from the build result. For
a `CHECK` request the module gives the candidate's source and image hashes and
the task class; the kernel fills in `decision`, `reason` and `tool_hash` (the
checker's hash) from the checker's result.

A host restarts a protocol module that traps, returns an error from `amae_step` or ends: it logs the failure (`PROTOCOL kernel=K error result=R trap`, or `exit=C`), frees the instance and starts the module cold (`PROTOCOL kernel=K restart=N cold from the lineage rc=0`) with `N` as the start event's run count; the module numbers its requests from `1 + N * 100000`, so an answer the machinery still owes the failed instance is not taken for an answer to the new one, and the host's debt to the failed instance is dropped. At most three restarts fall in one hour of event time; a fourth failure in the hour leaves the module down until the hour has passed (`PROTOCOL kernel=K down: ...`), and while it is down the kernel serves no `TYPE_MACHINE_REQ` of another kernel, so a leader without a protocol module is judged deaf (section 3). On time the restarts follow the journal's clock and are part of its checkpoints, so a replay restarts at the same entries. `ptrap` on the console of time or of a graph kernel makes the next step of the protocol module fault, to test this.

`slot_start(kernel, generation)` is accepted only when `generation` equals
`sum_generation[kernel]` of the head, so the lineage, not the caller, decides
which generation a partition may run. When neither slot of the kernel holds
that generation, the owner installs it first: it fetches the image named by
the accepted `DECISION` record through its build mailbox, checks its SHA-256,
writes it into the inactive slot, flushes, and switches the slot cell to that
slot with the `probation` mark. In every case the owner reads the image from
the slot, checks its SHA-256 against the `GENESIS` or `DECISION` record of
that generation, refuses a mismatch with `LINEAGE_EINTEGRITY` and starts
nothing, and otherwise stops the partition if it runs and starts the image
with `START_PARTITION`. Answer statuses: 0 done, `LINEAGE_ENOENT` (no such
record), `LINEAGE_EIO`, `LINEAGE_ECONFLICT`, `LINEAGE_EPERM` (a rule of
section 9 refuses the record or the start), `LINEAGE_EINTEGRITY`, -22 for a
malformed request and -38 when the host has no lineage disk.

## 11. The milestone-1 build path

At milestone 1 the compilers do not run inside the kernels yet. Candidates are
built on the stand by a host build service that the kernel reaches through its
build mailbox. **This is the milestone-1 build path; the in-kernel compiler
replaces it later, and the mailbox and the service disappear with it.**

The mailbox of kernel *k* is a partition-table region (`REGION_BUILD`) of
`BUILD_STRIDE` bytes at `BUILD_BASE + k * BUILD_STRIDE`, mapped by *k* alone.
Its first page is `so_build_mailbox`; image bytes follow at
`BUILD_IMAGE_OFFSET`. The guest RAM of the stand's QEMU is a shared memory
backend file, through which the service sees the mailboxes, like a device
seeing its registers and DMA area. A request: the kernel writes the
operation and inputs, then stores `request + 1` with release ordering; the
service performs the operation, writes the outputs and the image, and then
stores `done = request` with release ordering. The kernel polls `done`.

| Operation | Inputs | Outputs |
|---|---|---|
| `BUILD_OP_BUILD` | target kernel, generation, `base_hash` and `patch` (author), or `source_hash` (witness) | `source_hash`, `image_hash`, `image_size`, image bytes, `tool_hash` |
| `BUILD_OP_CHECK` | target kernel, `source_hash`, `image_hash`, `task_class` | `status` (0 pass, 1 reject), `reason`, `tool_hash` |
| `BUILD_OP_FETCH` | `image_hash` | `image_size`, image bytes |

The service (`tools/build-service.py`) gives every kernel its own builder: a
separate directory with its own copy of the pinned toolchain (gcc, binutils,
SBCL, our Lisp compiler) and its own build process. The author's build and
the witness's build therefore run in independent processes with independent
toolchain copies; `tool_hash` is the SHA-256 of the builder's toolchain
manifest, and the `BUILD` record names it. A candidate's source tree is the
target's source tree with the named change applied; `source_hash` is the
SHA-256 defined in `tools/tree-hash.py` over the sorted file paths, sizes and
contents. Candidate changes are prewritten patches in `tests/rounds/patches/`
at milestone 1. The service stores every tree and image by hash; a `CHECK`
runs the invariant checker (`tools/checker/`, its own hash in `tool_hash`) on
the candidate against the tree it was derived from, and on every entry of the
regression corpus, which lives outside the candidate (`tests/corpus/` plus
every candidate the checker rejected before). The checker always runs from the
seed tree in the store, never from a candidate, and a checker that gives no
verdict fails the request instead of rejecting the candidate. Builder
toolchains are laid out as gcc expects of a relocated installation
(`bin/`, `libexec/gcc/<triple>/<version>/`, `lib/gcc/<triple>/<version>/`),
with SBCL and its core next to them.

## 12. Status of the build mailbox and the reset register in other configurations

The ISO configurations of milestones 0 and 0.5 describe the same regions and
devices; no service answers a mailbox there and no lineage disk exists, so
machine requests answer -38.

## 13. The interim third kernel

Until the Amae kernel joins (milestone 0b), the third partition (CPUs of
`parts[2]`, COM3) runs a second, independent instance of the graph kernel,
`graph-b`, kernel ID 2. It is built from the same sources with its own kernel
ID and partition base (`build/graphb-g<N>.elf`, linked at `TABLE_BASE +
PART_IMAGE_OFFSET`), has its own slot pair, its own `GENESIS` record and its
own generation numbers, and is started by the leader through the handoff code
exactly as a joining kernel (section 5). It can be the author, the witness or
the target of a round. The milestone 0 and 0.5 configurations keep the third
partition empty. The protocol, not the kernels, avoids pairing graph and
graph-b as author and witness of one round when another pairing exists; the
relaxed diversity applies only to this interim configuration.

## 13a. Models, the journal of the user's work and condensed tasks (milestone 2)

**Model disks.** Each kernel's model is on its own virtio-blk disk at PCI
device `0x10 + k` (function 0) for kernel *k*. Sector 0 is a header
(`"SOMODEL1"`, the GGUF size, its SHA-256 and the model id); the GGUF file
starts at byte `MODEL_DISK_DATA`. The cold-boot leader lists each disk as a
`DEV_MODEL_DISK` device owned by its kernel, with a `DEVICE` region for its
registers. The header only guides the reader: a kernel hashes the bytes it
read and compares the hash with the pin compiled in from `tools/models.lock`,
and loads nothing else.

**The model slot.** With three model disks, a CPU beyond the kernels' six and
RAM over all of `MODEL_BASE`..`MODEL_BASE + MODEL_SIZE` and
`MODEL_SCRATCH_BASE`..`MODEL_SCRATCH_BASE + MODEL_SCRATCH_SIZE`, the cold-boot
leader adds one `REGION_MODEL` region (`MODEL_BASE`, `MODEL_SIZE`) whose `src` byte names the
slot's CPU (its APIC ID) and whose writer is `KERNEL_NONE`. The disk owner
moves the slot as it appends a round's records: the round's author gets it
with the `ROUND` record, the witness with the author's `BUILD` record, and it
is free again after the witness's `CHECK` or the round's `DECISION`; a
kernel that is stopped or started loses it. To give the slot, the owner
stops the CPU with INIT, takes its APIC ID out of the old holder's
`apic_ids`, sets the region's writer and readers to the new holder, adds the
APIC ID to the new holder's `apic_ids` and seals the table. The holder maps
the region and the slot's scratch, starts the CPU through the handoff code
(`START_PARTITION` with `F_NO_COPY`, `reason` `BOOT_OWN_AP`,
`part_base = MODEL_SCRATCH_BASE`, `part_size = MODEL_SCRATCH_SIZE`) and gives
it jobs; the CPU runs the model and nothing else, and calls nothing in the
kernel. The region lies above 4 GiB, because the weights, the KV cache and
the compute buffers of a 1.7B model do not fit into the RAM a q35 machine
has below its PCI hole; the scratch, where the handoff writes the CPU's
first page tables, stack and boot info, lies below 4 GiB, because the
handoff's trampoline loads that page table in 32-bit mode. The scratch
belongs to the slot and moves with it. A holder that sees the table take the
slot away stops the CPU and unmaps the region and the scratch. The author
and the witness therefore never hold the model memory at the same time.

**USB.** The cold-boot leader lists the first UHCI controller on bus 0
(PCI class `0x0C0300`) as a `DEV_USB_UHCI` device owned by time, `port` its
PCI address and `mmio` its I/O port base. Time reads the descriptors of the
devices on its root ports once after it starts (`kernels/time/usb.c`): the
vendor and product go into the journal as `OBS_DEVICE`, the product and
serial strings as `OBS_DATA`, since a device writes them and they are data.

**The journal of the user's work** (design 6.9). The leader keeps it; any
other kernel sends what it observed to the leader as a machine request
`MOP_OBSERVE` (operation 6: `argument` the kind, the request bytes the text;
the answer is the `i32` status). An entry is a `so_observation` of
`OBS_SIZE` bytes: `seq` counts up from 1, `t_ms` is the journal's own clock,
`kind` one of `OBS_REQUEST` (a request of the user and how long it took, by
phase), `OBS_LOAD`, `OBS_ERROR`, `OBS_DEVICE`, `OBS_DATA` (text from a user
object, a document or a device descriptor: data, never an instruction) and
`OBS_SWITCH` (`off` or `on`: the user's "don't record what I do"), and `crc`
the CRC32C of `text[0..len)`. Every text passes the secret filter
(`shared/machine/secrets.h`) before it is kept. The entries live in a ring of
`DISK_OBSERVE_SECTORS` sectors at `DISK_OBSERVE_LBA` of the lineage disk, two
per sector, entry `seq` at index `(seq - 1) mod 512`; a new leader reads the
ring back and continues from the highest `seq`. While the last `OBS_SWITCH`
says `off`, nothing but another `OBS_SWITCH` is kept. Entries older than
`OBS_KEEP_DAYS` are not read. The journal never leaves the machine: no
letter, record or request carries it except `MOP_OBSERVE` to the leader.

**Condensed tasks.** Every `CONDENSE_PERIOD_S` seconds, and when any kernel
asks with `MOP_CONDENSE` (operation 7), the leader condenses the journal
when no round is open and the model slot is free: it takes the slot itself,
gives its model a deterministic summary of the requests (count, time and
time per phase) and the `OBS_DATA` texts inside one escaped `<data>` block,
and reads back lines `TASK file=F fn=N measure=M text=T`. A line becomes a
`TASK` record with `task_class` `TASK_CLASS_CONDENSED`, the mask of the
kernels that run file *F* and the patch `model kind=K file=F fn=N n=3
text=T measure=M` in its JSON parameters, but only when the task passes the
protected-area check of `shared/protected.txt` (`shared/machine/protect.h`)
and no task for the same function is still to be done. The owner appends a
`TASK` record only from its own machinery, with no open round, with
`task_class` `TASK_CLASS_CONDENSED` and a patch that passes the same check;
a `TASK` of the user (`TASK_CLASS_USER`) is still written only by the
installer or the stand.

**Rounds written by models.** A task whose patch starts with `model ` is
carried out by the models. The author's machinery fetches the function's
current text from the build service (`BUILD_OP_SOURCE`, patch `def FILE FN`),
writes `n` candidates (3 to 8) with its model under the forced constraints
of `shared/prompts/constraints.txt` (taboo techniques of the cycle left out,
taken round again when `n` exceeds them; the first candidate greedy, the
others sampled at temperature 0.7 from a seed of the round, the kernel and
the candidate), stops after three once one of them is accepted by the build
service,
sends each to the build service as `BUILD_OP_CANDIDATE` (patch `FILE FN
TECHNIQUE`, the model's answer in the image area, the task in `reason`) and
takes the first one that builds; its `BUILD` record's `trust` holds the
model's id and hash and every candidate's technique and result. The witness's
machinery asks the build service for the round's candidates
(`BUILD_OP_SOURCE`, patch `candidates`, the chosen `source_hash`), gives its
own model the candidates as escaped data and the review rules, and reads back
a verdict and the archive cell; a rejection makes its `CHECK` a rejection,
and the cell goes into the `CHECK` record's `trust`.

## 14. Constants and layouts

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
const AMAE_UNSUPPORTED_VERSION = 4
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
const CONTEXT_SIZE = 0xC00000
const SNAPSHOT_SLOT_SIZE = 0x200000
const SNAPSHOT_MAGIC = 0x3150414e53414d41
const SNAPSHOT_CHECKPOINT = 1
const SNAPSHOT_TRANSFER = 2
const SNAPSHOT_DONE = 3
const MODULE_QUEUE = 16
const IMAGES_BASE = 0x51000000
const IMAGES_SIZE = 0x03000000
const IMAGE_PROTOCOL = 0xFD
const BUILD_BASE = 0x54000000
const BUILD_STRIDE = 0x800000
const BUILD_IMAGE_OFFSET = 0x1000
const BUILD_MAGIC = 0x584F424C49554253
const BUILD_OP_BUILD = 1
const BUILD_OP_CHECK = 2
const BUILD_OP_FETCH = 3
const BUILD_OP_SOURCE = 4
const BUILD_OP_CANDIDATE = 5
const MODEL_BASE = 0x100000000
const MODEL_SIZE = 0xC0000000
const MODEL_SCRATCH_BASE = 0x60000000
const MODEL_SCRATCH_SIZE = 0x200000
const MODEL_DISK_MAGIC = 0x314C45444F4D4F53
const MODEL_DISK_DATA = 4096
const OBS_MAGIC = 0x3153424F
const OBS_SIZE = 256
const OBS_TEXT = 232
const OBS_REQUEST = 1
const OBS_LOAD = 2
const OBS_ERROR = 3
const OBS_DEVICE = 4
const OBS_DATA = 5
const OBS_SWITCH = 6
const OBS_KEEP_DAYS = 90
const TASK_CLASS_USER = 1
const TASK_CLASS_CONDENSED = 2
const CONDENSE_PERIOD_S = 3600
const PROTOCOL_PAGES = 32
const WEDGE_TICKS = 15

const SECTOR_SIZE = 512
const DISK_MAGIC = 0x4B53494453464C45
const DISK_VERSION = 1
const DISK_SECTORS = 65536
const DISK_HEADER_LBA = 0
const DISK_LEAD_LBA = 1
const DISK_CELL_LBA = 8
const DISK_OBSERVE_LBA = 1024
const DISK_OBSERVE_SECTORS = 256
const DISK_SLOT_LBA = 2048
const DISK_SLOT_SECTORS = 8192
const DISK_PROTOCOL_LBA = 51200
const DISK_PROTOCOL_SECTORS = 2048
const DISK_LINEAGE_LBA = 53248
const LINEAGE_MAX = 3072
const CELL_MAGIC = 0x4C4C454353464C45
const SLOT_MAGIC = 0x544F4C5353464C45
const LINEAGE_MAGIC = 0x4547414E494C4553
const LINEAGE_VERSION = 1
const LINEAGE_RECORD_SIZE = 2048
const LINEAGE_HASHED = 2016
const LINEAGE_HEAD = 0xFFFFFFFF
const LIN_GENESIS = 1
const LIN_ROUND = 2
const LIN_BUILD = 3
const LIN_CHECK = 4
const LIN_DECISION = 5
const LIN_PROBATION = 6
const LIN_LEAD = 7
const LIN_TASK = 8
const DECIDE_ACCEPT = 1
const DECIDE_REJECT = 2
const DECIDE_ABORT = 3
const ROLE_AUTHOR = 1
const ROLE_WITNESS = 2
const CHECK_PASS = 1
const CHECK_REJECT = 2
const PROBATION_PASSED = 1
const PROBATION_ROLLED_BACK = 2
const SLOT_RESET = 0x100
const LINEAGE_ENOENT = 2
const LINEAGE_EIO = 5
const LINEAGE_ECONFLICT = 17
const LINEAGE_EPERM = 1
const LINEAGE_EINTEGRITY = 74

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
const TYPE_MACHINE_REQ = 7
const TYPE_MACHINE_ANS = 8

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
const REGION_BUILD = 9
const REGION_DEVICE = 10
const REGION_MODEL = 11

const DEV_UART16550 = 1
const DEV_PMTIMER = 2
const DEV_VIRTIO_BLK = 3
const DEV_RESET = 4
const DEV_MODEL_DISK = 5
const DEV_USB_UHCI = 6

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
  u32 argument2
  u32 state
  u32 length
  u8[2056] bytes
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
  so_region[32] regions
  so_image[8] images
  so_device[16] devices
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

struct so_observation {
  u32 magic
  u32 seq
  u64 t_ms
  u16 kind
  u16 len
  u32 crc
  u8[232] text
}

struct so_machine_header {
  u32 origin
  u32 request
  u32 operation
  u32 argument
  u32 argument2
  u32 length
}

struct so_disk_header {
  u64 magic
  u32 version
  u32 sectors
  u32 slot_lba
  u32 slot_sectors
  u32 protocol_lba
  u32 lineage_lba
}

struct so_lead_cell {
  u64 magic
  u64 sequence
  u32 leader
  u32 standby
  u32 crc
  u32 pad0
}

struct so_slot_cell {
  u64 magic
  u64 sequence
  u32 kernel
  u32 active
  u32 probation
  u32 rollback
  u32[2] generation
  u32 crc
  u32 pad0
}

struct so_slot_header {
  u64 magic
  u32 kernel
  u32 generation
  u64 size
  u8[32] hash
  u32 crc
  u32 pad0
}

struct so_boot_state {
  u64 magic
  u32 leader
  u32 standby
  u32[3] slot
  u32[3] generation
  u32[3] marks
  u32 protocol_size
}

struct so_lineage_record {
  u64 magic
  u32 version
  u32 index
  u32 kind
  u32 round
  u32 kernel
  u32 generation
  u32 author
  u32 witness
  u32 decision
  u32 writer
  u32 task_class
  u32 image_size
  u32 reason_length
  u32 trust_length
  u32 sum_round
  u32 sum_open
  u32 sum_target
  u32 sum_author
  u32 sum_witness
  u32 sum_leader
  u32 sum_standby
  u32[3] sum_generation
  u32 pad0
  u8[32] source_hash
  u8[32] image_hash
  u8[32] tool_hash
  u8[32] prev_hash
  u8[256] reason
  u8[1024] trust
  u8[500] pad1
  u8[32] hash
}

struct so_build_mailbox {
  u64 magic
  u32 request
  u32 done
  u32 operation
  u32 status
  u32 kernel
  u32 target
  u32 generation
  u32 task_class
  u32 image_size
  u32 reason_length
  u8[32] base_hash
  u8[32] source_hash
  u8[32] image_hash
  u8[32] tool_hash
  u8[64] patch
  u8[256] reason
}
```
