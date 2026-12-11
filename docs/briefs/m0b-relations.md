# Milestone 0b: the relations kernel in Amae

The third kernel of the system is written in Amae and replaces the interim
graph-b instance. Its contract is `docs/design/kernel.md` in tym83/amae,
section 6.10 ("How the relations kernel is built") and step 5 of section 14;
the operating system's side is `docs/design.md` (sections 6.0, 6.4, 10) and
`shared/spec.md`. Read both before writing code. This brief fixes the scope,
the order and the checks.

## What exists

- Amae main `b349af63cfb54df78e3d8d3b4d6b3ff4b6515b53` has all four kernel
  capabilities: bytes, machine words and `durable` (kernel-words), `use c
  function`, regions and ports (kernel-c), `lib/wasm.amae`, a WebAssembly 1.0
  interpreter written in Amae (kernel-wasm-interp), and the kernel layer with
  `--platform=kernel`, `make kernel`, entry, two worlds and interrupts as
  events (kernel-platform). `kernel/relations.amae` in that repository is the
  join test kernel: entry, page tables, two worlds, heartbeat on the timer
  interrupt, letters with CRC32C. It is the starting point, not the result.
- This repository (branch `feat/m2`, which this branch starts from) has the
  time kernel (C), the graph kernel (Lisp) run twice as graph and graph-b,
  the protocol module (`protocol/protocol.amae`, built against the Amae pin
  in `tools/amae.lock` with the `protocol/platform.c` workaround), the
  machinery (`shared/machine/`), lineage, rounds, and the tests `tests/m0.py`,
  `m05`, `m1a`, `m1b`, `m2` run by `tests/m1b.sh` and `tests/m2.sh`.
- Measured in Amae (`tests/limits.json`): the interpreter runs about 818,000
  wasm instructions per second on hosted, and one shell event takes 72 ms, so
  by role matching the relations kernel never takes the leader role (the
  leader needs 16 ms). It can be author and witness.

## Pin

Add a second line to `tools/amae.lock` for the kernel toolchain (compiler and
`lib/bonds.amae` from Amae main `b349af6`, copied with `git archive` the same
way as the existing lines) and use it only to build the relations kernel. The
protocol keeps its current pin and `platform.c` until milestone 2 is merged;
moving the protocol to `elsewhere` and `ask machine` is separate work.

## Stage 1: the kernel joins the machine in partition 3

The relations kernel boots in the third partition instead of graph-b, with
its own `KERNEL_ID`/name `relations`, and does everything graph-b does at
the machine level:

- heartbeat and presence (spec 6.4), letters and rings with epochs and
  resync, the boot letter, the status page, `STAT`/`HB` lines on COM3 in the
  format of the other kernels;
- the protocol module (`build/protocol.wasm`) run in `lib/wasm.amae` with the
  imports of spec section 10 (`letter_send`, `timer_set`, `lineage_read`,
  `lineage_write`, `slot_stop`, `slot_start`, `console`), event-driven through
  `amae_step`, with fuel per step and snapshots between steps that wasm3 and
  WAMR can restore (spec sections 6–7);
- the machinery requests forwarded to the leader, relief (being stopped and
  restarted by the leader, booting a new generation of another kernel when it
  is the successor), the silence and deaf-leader rules added on `feat/m2`
  (`shared/machine/machinery.h`);
- invariant 2 holds on the final ELF (`tools/check-inv2.sh`); the CR3 write in
  Amae's static `paging_load` may need a by-symbol allowance in
  `tools/check_inv2.py`: add it narrowly, with a negative fixture that a CR3
  write elsewhere is still rejected.

Check: `tests/m0.py`, `m05`, `m1a` and `m1b` pass with the relations kernel in
partition 3 (the tests name the third kernel through one variable, not a
literal `graph-b`), including leader handover, takeover, rounds where the
relations kernel is author and witness, and the new `journal` and `deaf`
scenarios. graph-b stays buildable as a fallback image until the acceptance
of this milestone.

## Stage 2: the paradigm of 6.10 in the main loop

Souls for processors, devices and modules; the kernel's duties as souls
(`heart`, `courier`, `watcher`, `keeper`, `mediator`); one turn as section
6.10 lists it (events, matching with `gs_match` and consent, steps within
fuel, consequences through `trust_relate` and `trust_forgive`); wounds
instead of kill; mediation; parting through `part_reconcile` before the
handoff stops the partition; what fades and what is durable; the COM3 lines
`MATCH`, `WOUND`, `TRAP`, `MEDIATE`, `PART`, `MAILBOX`, `WEDGE`.

Check: every row of the table "Tests that show the paradigm" in 6.10 is a
test on the real kernel on the stand, with a golden COM3 log, and passes.

## Out of scope

Running a language model inside the relations kernel (milestone 2 runs
models in the kernels under TCG). The relations kernel takes part in rounds
of milestone 1B; whether and how it hosts a model is an open question for
after this milestone. Record what blocks it in the log.

## Rules

- No builds or QEMU on the Mac. The stand is the VM reached with
  `timeout 90 /private/tmp/claude-501/s/896529030157/scratchpad/m0.sh
  '<command>'`. Work in a separate tree on the stand (`~/rk`), never in
  `~/m2/dev`: a scenario 15 run of milestone 2 is going on there and must not
  be disturbed. Run QEMU under `nice -n 10`, at most one machine at a time,
  delete `build/**/ram` files after each run, and keep the disk under 90 %.
  Long runs are detached (`setsid nohup timeout <N>h ... & disown`) and
  polled with short commands; never `pkill -f` a pattern that can match your
  own command line, anchor it with `^`.
- Code, comments, commit messages and English docs in English. Commits with
  `--signoff` and exactly one trailer `Assisted-by: LLM`; semantic messages.
  Do not push; do not touch `master` or `feat/m2`.
- Keep a log in `docs/briefs/m0b-log.md` in the style of the other logs:
  what was done, what was measured, what failed and why, open questions.
- Report with the stand output: commands and their PASS/FAIL lines. Nothing
  counts as done without them.
