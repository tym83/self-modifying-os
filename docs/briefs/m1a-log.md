# Milestone 1, part A work log (append-only)

## 2026-12-07 — acceptance prerequisite conflict

Stopped before implementation under the brief's instruction to stop and report
with evidence when a requirement is infeasible. No acceptance check is waived.

The accepted-graph-round check cannot satisfy the required quorum on the
current two-kernel topology:

- `docs/design.md:33` and invariant 4 (`docs/design.md:225`) exclude the
  round target from voting and require two different voting kernels.
- Amae review requirement 5 (`docs/design.md:359`), also explicitly required
  by this brief, requires two healthy unchanged kernels to accept a new
  generation.
- `shared/spec.md:5` describes the third partition as reserved and empty.
  `kernels/time/boot.c:316` initializes it to `SO_PART_EMPTY`; lines 403–404
  report that reservation at boot. Only time and graph have implementations.
- When graph is the target, time is the only eligible voting kernel. Two
  Wasm fixtures or independent host build processes do not constitute two
  different healthy unchanged kernels. Allowing graph to vote for its own
  replacement would violate invariant 4.

Resolving this requires an explicit scope decision: supply a third running
kernel (including an explicitly authorized test-only third participant), or
revise the two-kernel acceptance requirements. The existing permission to use
scripted Wasm decisions does not specify a third kernel implementation or an
exception to the quorum requirement. No substitute protocol was introduced.

Stand access was verified using the wrapper named by `SELFOS_STAND`:
`uname -a` returned Linux on `vm-instance-m0`; gcc, SBCL and QEMU are present.
`~/m1a` does not yet exist. No build or guest execution was performed on the
Mac or the stand in this attempt. No m0, m05 or m1a test result is claimed;
there are no new PASS lines. Existing m05 results remain historical evidence
in `docs/briefs/m05-log.md`.

Branch: `feat/m1a`. The pre-existing modification to `BACKLOG.md` was left
untouched. Only this log was added; kernel code and tests were not changed.

## 2026-12-07 — interim configuration: graph-b as the third kernel

Under `docs/briefs/m1a-decision.md`, a second instance of the graph kernel,
graph-b (kernel ID 2), runs in partition 3 on COM3 with its own slots,
generations and GENESIS record, started by the leader as a joining kernel
(spec section 13). Rounds have three kernels: target, author and witness.
The fixtures pair author and witness across kernel types whenever another
choice exists: a round of graph has author time and witness graph-b, and a
round of graph-b under graph as leader has author graph and witness time.
This is an interim configuration until the Amae kernel joins.

## 2026-12-07 — implementation notes and deviations

- **Lineage disk owner.** The virtio-blk lineage disk (modern PCI only) is
  driven only by its owner, the current leader (lead decision A). A standby
  that takes over resets the device, verifies the chain and appends `LEAD`.
  Other kernels reach the disk through `MACHINE_REQ`/`MACHINE_ANS` letters.
- **Transport of machine requests.** Requests and answers travel as letters
  on the existing shared-memory rings (`LETTER_KIND_SYSTEM`, types
  `MACHINE_REQ` and `MACHINE_ANS`); time journals them, and journals its own
  owner answers as `J_ANSWER`, so replay reproduces every answer.
- **Bootstrap CPU.** On the UEFI path the machine runs with `-smp 7`: the
  firmware's bootstrap CPU runs time's cold boot and then parks, because an
  INIT to it would enter the firmware's reset path, not our trampoline.
- **Shared machinery header.** The owner and requester logic is one C header,
  `shared/machine/machinery.h`, included by time and by graph's C side; each
  kernel supplies the hooks (page allocation, letters, partition stop and
  start, answers). It is protected code (areas.json) like the handoff code.
- **WEDGE_TICKS = 15.** A main loop that stops taking heartbeat steps lets the
  beat word stop within one and a half seconds (spec section 3); the ISO
  check `B` wedges time with the `wedge` shell command.
- **Event order and space debt** follow the Amae reference hosts (spec
  section 6); `make host-check` checks both kernels' hosts.
- **Checker.** Rule 6 (LAPIC-valued windows) now explains windows fixed by
  direct branches or neighbouring pointers, after the m0 regression found a
  chance window in time's image; `movq`/`movd` stores are no longer treated
  as reads; stores into another partition at a known address and clearing
  the LAPIC enable bit are rejected (scenario 19 fixtures).
- **Candidates are built without tests.** The migration module that every
  image embeds moved from `tests/` to `shared/wasm/`, because invariant 5
  keeps tests out of candidates.

## 2026-12-07 — acceptance run on the stand

`tests/m1a.sh` on the stand (`~/m1a`), one run from a clean build store:
`m0: 10/10 checks passed`, `m05: 7/7 checks passed`, `repro ok` without the
plant and `repro FAIL` (time.elf, selfos.iso, lineage.img differ) with it,
`make host-check` PASS for both kernels' hosts, and `m1a: 24/24 checks
passed`. Every acceptance point of the brief and scenarios 12–14, 16–19 and
21–24 are named checks; 12, 18, 23 and 24 state which part needs the Amae
protocol or the models of milestone 2 and which check covers their
machinery.

Faults found and fixed on the way: the ICH9 (q35) machine replaces i440FX on
the UEFI path because only its FADT names a reset register; time started
graph's generation 1 at every cold boot even when the slot cells selected
generation 2; the build service's gcc copy, checker location and checker
crashes; the checker's treatment of `movq` stores and chance LAPIC windows;
the planted faults counted ticks across restarts.
