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
