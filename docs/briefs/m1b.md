# Brief: milestone 1, part B — the kernel protocol in Amae

Read first: `docs/design.md` sections 6.5, 6.6, 6.7, 6.8, 6.12 (character of kernels, trust for novelty), 6.18 (the protocol, the module interface, the four Amaenetes mechanisms, the round requirements from the Amae review), 12 (scenarios 12–14, 16–19, 21–24) and 14 (milestone 1); `shared/spec.md`; `docs/briefs/m1a.md`, `m1a-decision.md`, `m1a-log.md`. Part A is done on this branch's base (`tests/m1a.sh` 24/24): every import the protocol needs is served for real, and rounds are driven by WebAssembly test fixtures under `tests/rounds/`. Part B replaces those fixtures with the real protocol.

## Goal

The kernel protocol is an Amae program compiled to a WebAssembly module and run in every kernel (time: wasm3, graph and graph-b: WAMR). It decides rounds: chooses the target by rotation with regard to the task, chooses the author among the two unchanged kernels by stable matching of tasks and kernels (`gs_match`), makes the third kernel the witness, collects consent of author and witness (`consent` / `together … apart`), writes the single CAS decision to lineage, keeps trust between kernels (`trust_relate`, `trust_forgive`, wounds and scars stored in signed lineage, never in faded runtime memory), runs probation and asks for rollback, resolves disputes with `mediate_*`, and prepares a kernel for rebuilding with `part_reconcile`. Every requirement of design 6.18 holds, including: one atomic decision per round, only the author touches the candidate, round number and roles derived from lineage, the author's standing read from lineage, restoring an accepted generation needs one healthy kernel and accepting a new one needs two.

## Amae toolchain (from the Amae project, not yet merged there)

- Compiler and wasm runtime: `~/projects/amae/wt/freestanding-wasm`, commit 097e44b (branch feat/freestanding-wasm; PR 2 is not merged yet). Docs: `docs/design/freestanding.md` (section 6.3a), `docs/reference.md`, `Makefile` (`make test-wasm`, `tests/wasm/hosts.mk`).
- Relations library: `lib/bonds.amae` from branch `feat/bonds` of `~/projects/amae/tainted` (PR tym83/amae#57).
- Do not modify the Amae repository. Copy what you need by `git archive <commit>` into the stand, pin the exact commits in `tools/amae.lock` (repo, commit, tree hash), and build the protocol module reproducibly on the stand. If you find a bug or a missing feature in Amae, write it to `docs/briefs/m1b-amae-requests.md` with a minimal reproducer and work around it only if the workaround is not a substitute for the protocol.

## Deliver

1. `protocol/` — the protocol in Amae (one program, several souls: the kernel itself, each peer, the round), compiled to `build/protocol.wasm`, loaded by every kernel at boot as its protocol module.
2. A build rule and reproducibility check for `protocol.wasm` (two builds, identical bytes) included in `tools/repro-check.sh`; its hash recorded in lineage like a kernel image.
3. `tests/rounds/` fixtures stay only as fixtures for the machinery checks of part A; every scenario that part A marked "(machinery)" because it needed the protocol now runs with the real protocol and drops that mark.
4. `tests/m1b.sh`, oracles outside the guest: m0, m05 and m1a stay green; a full cycle in which each of the three kernels (time, graph, graph-b), the lead included, is rebuilt in turn by rounds the protocol decides; a rejected candidate and the author's trust falling, then forgiven after later accepted generations; a silent witness; the leader halted mid-round and the standby finishing or aborting it correctly; the protocol module migrating between kernels in the middle of a round (snapshot between steps) without a double decision; scenarios 12–14, 16–19, 21–24 with the protocol.
5. Spec: add amae_step codes 5 (event out of order) and 6 (fault) to `shared/spec.md` section 6.

## Where and how

Work in this worktree `~/projects/selfos-m1b`, branch `feat/m1b` (do not switch branches; do not touch `~/projects/self-modifying-os`, which holds feat/m1a). Edit on the Mac, never build or run on the Mac; stand access in the file named by `SELFOS_STAND`; use `~/m1b` on the stand. English everywhere, `git commit --signoff`, semantic messages, only extra trailer `Assisted-by: LLM`, commit per block, do not push. No placeholders or stubs, no substitute protocol in C or Lisp. Append to `docs/briefs/m1b-log.md`. Do not stop for questions answerable from the design; finish with `tests/m1b.sh` green on the stand and report verbatim PASS lines, deviations with evidence, Amae requests, and the commit list.
