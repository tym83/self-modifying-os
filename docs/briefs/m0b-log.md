# Milestone 0b work log (append-only)

## 2026-12-11 — stage 1: the relations kernel in partition 3

### What was done
- **Pin.** `tools/amae.lock` has a second line, `kernel-compiler`, for the
  kernel toolchain at Amae main b349af6 (tree 37e1613d), and a
  `kernel-bonds` blob line. The protocol module keeps its own pin and
  `platform.c`.
- **Build.** `tools/build-relations.sh GEN` builds `build/relations-gGEN.elf`
  from `deps/amae-kernel` with the layout generated from this tree's spec,
  writes a two-column symbol map next to the image and runs invariant 2. An
  image that fails the check is removed so make does not take it as built.
  The generation comes from a generated `lib/kernel/generation.amae`, so g1
  and g2 differ only in it.
- **One variable names the third kernel.** `THIRD` (default `relations`,
  `graph-b` keeps the interim kernel buildable) chooses the partition-3
  image of the lineage disk, the image the build service builds for kernel 2,
  and the name time, graph, the machinery and the tests print for kernel 2.
- **The kernel** (`kernels/relations/`): `letters.amae` implements rings with
  epochs, resync, CRC32C, the full-ring and reset protocol and the corrupt
  report; `relations.amae` has the souls `opening` (page tables, status page,
  PAGING, BOOT and RESUME lines), `heartbeat` (presence, HB and STAT lines,
  the boot letter, every ring served each tick), `courier`, `echo` (processor
  1, its silence printed as SILENT), and `host`, the protocol module.
- **The module host** (`lib/kernel/host.amae`): the protocol image from the
  image store, `amae_init`, the start event with `AMAE_CLOCK`, `AMAE_FATE`
  and `AMAE_DETERMINISTIC`, one event per `amae_step` and its debt settled.
  Lineage and slot requests are machine requests to the leader; BUILD and
  CHECK records go through this kernel's build mailbox first. A forwarded
  request is given up after 300 s and the leader counts as deaf (and silent)
  after 120 s without an answer, as in `shared/machine/machinery.h`.
- **Checker.** The raw opcode scan rejected relations-g1 because the rel32
  of a call read `0F 37` (GETSEC). A match wholly inside the displacement of
  a direct branch is now that instruction's operand, unless a branch target
  or an image constant points into the instruction; the fixture
  `tests/inv2/bad-getsec-in-call.S` plants exactly that and is rejected.
  No CR3 allowance was needed: the kernel layer writes CR3 only in its
  memory code.

### Measured on the stand
- `python3 tests/m0b.py` (scenario join, the milestone-1 machine with the
  idle fixture): `m0b: 7/7 checks passed` before the module host;
  relations hears time and graph within two seconds, 31 HB lines in thirty
  seconds, about 1350 letters received from each peer, 4324 leaf mappings
  over two processors, all inside the own partition and granted regions.
  With the module host: `PROTOCOL kernel=relations says STEP
  fixture=graph-rule scenario=9 kernel=2` and `start rc=0 bytes=2383`,
  the same lines as time and graph print.
- All 19 planted invariant-2 fixtures are rejected; time, graph-g1,
  relations-g1 and relations-g2 pass.

### Failed and why
- `kind`, `now` and `to` are reserved words in Amae; the first compile
  failed on them.
- A stale ld map named `relations-g1.elf.map` crashed `check_inv2.py`; the
  build now writes the nm map there.
- g1 and g2 were identical until the generation came from a generated file.
- The first module start failed: `wasm_event_start` takes unpadded strings
  and pads them itself.

- **m1a with relations in partition 3.** `tests/m05.sh` gives `m0 10/10`
  and `m05 7/7`; repro and the planted nondeterminism pass. In `tests/m1a.py`
  checks 3a, 3b, 3c, 4, 5, 5a, 6a, 6b, 12, 13, 16, 17, 19, 22 and 23 pass with
  relations as the third kernel. In the accepted round relations is the
  witness: it builds through its mailbox (`BUILD kernel=relations ...
  role=witness image=3f8f425c41f99428`), checks (`CHECK ... result=pass`)
  and loses the decision race to the author through the leader
  (`decision-write by=witness conflict status=-17`), as check 3a expects.

### Failed and why (continued)
- `make -j4` built relations g1 and g2 at once in the same work directory;
  one link read half-written objects. The build now takes a lock.
- **A relations generation started by the leader stops at once.** In the
  lead scenario graph, now the leader, accepts relations generation 2 and
  starts it through the handoff (`SLOT kernel=graph start subject=relations
  slot=1 gen=2 rc=2`, both processors counted). The new kernel prints only
  `STOP kernel=relations cpu=-1 partition table of another version`, the
  kernel layer's check of the boot record and the table, before any Amae
  code runs. QMP read right after the stop (the probe that became `M0B_ONLY=restart python3 tests/m0b.py`) shows an
  intact table (magic, spec version 1) and an intact boot
  record at 0x30020000 (kernel 2, generation 2, reason 2, starter 1, table
  0x50000000); the identity map the handoff built maps 0x50000000 and its
  accessed bit is set; processor 1 waits in `kernel_main` with the boot
  record in `rdi`. The same builder-built image boots cold from the lineage
  disk with all lines. Graph restarts time through the same handoff without
  trouble, so the difference is in the kernel layer's start after a
  previous run of the same partition. Check 7 (lead) therefore fails;
  request 4 below.

### Open questions
- Relief, `slot_stop` and `slot_start` need the handoff's STOP_CPUS and
  START_PARTITION, which Amae code cannot reach (request 1 below). The
  relations kernel never leads by role matching, and only the standby
  relieves a silent leader, so relief by relations is needed only when it is
  the standby; slot requests are forwarded to the leader like the others.
- m1b's lead and mediation scenarios expect kernel 2 to take the lead,
  which role matching never gives the relations kernel (its 72 ms shell
  event exceeds the 16 ms leader budget). Those scenarios need a decision:
  either relations is exempt from leading and the scenarios use graph and
  time only, or the leader budget is relaxed for it.

## 2026-12-13 — stage 1: the protocol module of milestone 1B in the relations kernel

### What was done
- The module host prints a `STEP kernel=relations n= event= fuel= ms=` line
  per `amae_step` and `MACHINE` lines for each forwarded, answered and
  refused machine request. Pieces of a letter between the two worlds are
  1536 bytes.
- `M0B_ONLY=speed python3 tests/m0b.py` boots the milestone-1B lineage
  (`build/protocol.wasm`, no tasks) and judges every step by the 1.25 s of
  Amae's `docs/design/kernel.md` 8.2.

### Measured on the stand
- An m1b reject run (2026-12-11, `build/m1b-run/reject`) never came to a
  round with the relations kernel taking part. Loading the 602,407-byte
  protocol module took 234 s. The module's lineage reads were forwarded to
  time and answered (`MACHINE kernel=relations answer request=N op=2
  length=2052`), but every answer reached the module more than 30 s after it
  asked, so the module asked again each time (`REQUEST ... head unanswered
  after 30 s, reading the lineage again`). Unanswered requests piled up in
  the debt until `wasm_host_import` refused every new one with -11 (545
  times before the run timed out).
- The speed scenario measures why:

      PASS speed 1 the protocol module loads and starts: PROTOCOL kernel=relations loaded bytes=602407 in 238 s | PROTOCOL kernel=relations start rc=0 bytes=602407
      FAIL speed 2 every amae_step within 1.25 s: 157 steps in 25 min; start event fuel=15754713 ms=284093; later steps: median fuel=323020 max=[1052789] median ms=5733 max=[19885]; 58549 wasm instructions/s through the host; protocol lines: graph 5, relations 39

  The start event alone takes 15.8 million instructions and 284 s.

### Failed and why
- A step of the protocol module costs 320,000 to 1,050,000 wasm instructions
  (a timer event about 320,000, an answer event about 1,050,000), and
  lib/wasm.amae runs about 58,000 a second in the kernel under TCG, so a
  step takes 5.5 to 18 s. The design allows 1.25 s. The host's copies of
  the module's 2 MiB memory are not the main cost by estimate: a pass of
  200,000 instructions takes about 3.4 s, and a few copies of 2 MiB per pass
  take milliseconds even under TCG (not measured separately). Under TCG the
  protocol module therefore cannot play its part in the relations kernel,
  and the m1b scenarios with relations in partition 3 cannot pass; the
  m1a scenarios, whose fixtures cost little per step, do (2026-12-11).
- Stage 1 is therefore not green: m0 and m05 pass, m1a passes except check
  7 (request 4), and m1b fails on speed (request 5). Stage 2 was not
  started, as the brief orders.

### Open questions
- Which side gives: the interpreter (request 5), a lighter protocol step
  (the protocol could keep its view smaller or split a tick across several
  events), or a TCG-specific budget for the relations kernel. With KVM the
  hosted rate (818,000 a second) would make a timer step about 0.4 s and an
  answer step about 1.3 s, inside or at the budget, but the stand has no
  `/dev/kvm`.
- A language model inside the relations kernel (out of scope here) is
  blocked by the same rate: at 58,000 instructions a second an interpreted
  model would be thousands of times too slow; it would need native code
  through the kernel layer, which ADR-K1 rules out for decisions but not
  necessarily for arithmetic.

## 2026-12-30 — stage 1: heavy protocol events in parts of bounded fuel

### What was done
- **Pin.** `kernel-compiler` and `kernel-bonds` in `tools/amae.lock` move
  to Amae main e4e9f94 (tym83/amae#94 merged: numbered moments, about
  850,000 wasm instructions a second under TCG); tree fe67c8c8, bonds blob
  1cda50f4.
- **Events in parts.** `host_turn` gives the current event at most the fuel
  it is given, 400,000 from the host soul (about 0.5 s). When `wasm_run`
  runs out, the call stays in `st["inst"]` with its stack, `st["busy"]` is 1
  and the next turn resumes it. While an event is unfinished, no new event
  is taken: protocol letters wait in `st["incoming"]`, machine answers in
  `st["answers"]`, and `host_poll` is not run, so the requests the event
  makes are forwarded after it ends. The debt is settled and the module's
  letters leave only in the part that finishes the event, so DECISION,
  restart and status letters, lineage writes and snapshots happen at the
  same points as before. The start event still runs whole. Every part
  prints `STEP kernel=relations n= event= fuel= ms= part= done=0|1`; the
  last part adds `event_fuel=` and `event_ms=`, which m0b reports.
- **m0b restart.** COM3 is searched for generation 2's BOOT line from the
  halt on: in one run the line was already there when the test read
  graph's SLOT start line.

### Results (pod amae-build-2, /work/selfos-fuel)
- With 800,000 fuel per part: run 1 `m0b: 11/11` (largest later part
  800,031 fuel in 1,048 ms); run 2 `m0b: 10/11`, speed 2 failed on a part of
  800,000 fuel in 1,611 ms and a whole event of 664,747 fuel in 1,435 ms
  while the stand ran at half speed.
- With 400,000: `m0: 10/10`, `m05: 7/7`, `m1a: 24/24`. m0b run 1
  `10/11` (the restart race above, fixed before run 2; speed 2 passed with
  its largest later part at 589 ms), then runs 2, 3 and 4 `m0b: 11/11`
  three times in a row, largest later part 567, 1,003 and 582 ms (median
  about 450 ms); the heaviest event, 4.78 M fuel, takes about 5.5 s across
  its twelve parts.

## Requests to Amae

1. **No path from Amae to the handoff.** `pf_machine` answers -38, and
   `kl_ho_stop_cpus` and `kl_ho_start_partition` exist in
   `runtime/kernel/kernel.c` but have no `amae_c_` alias, while `use c
   function` reaches only `amae_c_NAME` symbols. Reproducer: `grep -n
   amae_c_ runtime/kernel/*.c` at b349af6 lists only the `kl_fp_*` aliases
   of `fp.c`. Needed: aliases (or a `pf_machine` operation) for STOP_CPUS and
   START_PARTITION with a request built from the partition table, so a
   relations kernel that is the standby can relieve a silent leader.
   Work-around if needed: a small C object linked through `use c function`
   that wraps the two calls, scoped to the relations kernel.
2. **The liveness stamp is keyed on the soul name `heartbeat`,** while
   kernel.md 6.10 names the duty `heart`. Reproducer: rename the soul to
   `heart`; the beat word stops and the peers print SILENT. Needed: one name
   in both places, or the duty named by a declaration.
3. **`wasm_next_event` answers every pending request with -38 itself** and
   keeps only id, op and the first argument of a request in the debt.
   Reproducer: `wasm_host_import` with `lineage_write`, then
   `wasm_next_event`: the answer event carries -38 although the host has a
   lineage store. Needed: a flag that leaves requests to the host, and the
   request's second argument and bytes in the debt. Work-around: the
   relations host keeps its own request table, makes the answer events
   itself and clears the request count before calling `wasm_next_event`.
4. **The kernel layer refuses a restart by the leader.** Reproducer: on
   this repository, on the stand, `M0B_ONLY=restart python3 tests/m0b.py`
   (the lead fixture until graph starts relations generation 2, then QMP
   dumps); COM3 of `build/m1a-run/m0b-restart` ends in
   `STOP kernel=relations cpu=-1 partition table of another version` while
   the table and the boot record read back intact. Needed: the setup check
   to print which comparison failed (the address, the magic or the version
   it read), so the cause can be found; and then a start that works after a
   previous run in the same partition.
5. **The interpreter is too slow for the protocol module under TCG.**
   Reproducer: on this repository, on the stand, `M0B_ONLY=speed python3
   tests/m0b.py`: STEP lines on COM3 of `build/m1b-run/m0b-speed` show about
   58,000 wasm instructions a second and 5.5 to 18 s per `amae_step` of
   `build/protocol.wasm`; loading the module takes 238 s. Needed: about ten
   times the rate in the kernel under TCG (for example a dispatch that does not
   run one Amae statement per wasm instruction), or a statement from Amae of the rate the design can reach,
   so the operating system can size the protocol's step to it.
