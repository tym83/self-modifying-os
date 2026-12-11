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

### Open questions
- Relief, `slot_stop` and `slot_start` need the handoff's STOP_CPUS and
  START_PARTITION, which Amae code cannot reach (request 1 below). The
  relations kernel never leads by role matching, and only the standby
  relieves a silent leader, so relief by relations is needed only when it is
  the standby; slot requests are forwarded to the leader like the others.
- m1b's lead and mediation scenarios expect graph-b to take the lead.

## Requests to Amae

1. **No path from Amae to the handoff.** `pf_machine` answers -38 and the
   kernel layer has no alias for `kl_ho_stop_cpus` or
   `kl_ho_start_partition`; `use c function` reaches only `kl_fp_*`.
   Reproducer: `grep -n amae_c_ runtime/kernel/*.c` at b349af6 lists only
   the `kl_fp_*` aliases, and `pf_machine` in `runtime/kernel/pf.c` returns
   -38 for every operation. Needed: an operation (or `amae_c_*` aliases) that calls the
   accepted handoff blob for STOP_CPUS and START_PARTITION with a request
   built from the partition table. Work-around if needed: a small C object
   linked with `use c function` that wraps the two calls, scoped to the
   relations kernel.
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
