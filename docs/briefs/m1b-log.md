# Milestone 1 part B: work log

## 2026-12-07

**Toolchain.** The pinned Amae commits are copied into the stand with
`git archive`, never edited:

    git -C ~/projects/amae/wt/freestanding-wasm archive 097e44b | m0.sh 'mkdir -p ~/m1b/deps/amae && tar x -C ~/m1b/deps/amae'
    git -C ~/projects/amae/tainted show 61770ee:lib/bonds.amae | m0.sh 'mkdir -p ~/m1b/deps/bonds/lib && cat > ~/m1b/deps/bonds/lib/bonds.amae'

`tools/build-protocol.sh` checks both against the tree and blob ids in
`tools/amae.lock` before it builds. The runtime of the pinned compiler drops
letters and machine answers on wasm (requests 1-4 in
`m1b-amae-requests.md`), so `protocol/platform.c` replaces its wasm glue
and carries events and commands as lines of text; the protocol itself is
`protocol/protocol.amae`.

**Protocol.** Souls `kernel` (hears the kernel, keeps the lineage copy,
plays its role), `round` (the vote, `together with` the other decider's
peer, by consent) and one `peer` per other kernel. State lives in notes and
in the lineage: roles, round numbers, trust (bonds `trust_relate`,
`trust_forgive`, scars and forgiveness in the `trust` bytes of DECISION and
PROBATION records) are read back from the lineage on every step, so a
restarted or moved copy goes on from the same place. Targets rotate among
kernels that a pending TASK names; the author is matched to the task with
`gs_match` (spoiled trust last, then fewer accepted generations, then less
wariness); the third kernel is the witness. A target that is the lead first
gets the lead moved by a planned LEAD record.

**Machinery.** TASK records (written by the user through `mkdisk --task`,
refused from the protocol), a GENESIS record for the protocol module that
time checks before running it, the planned lead switch (old owner hands the
table and disk over; time takes them by polling, graph's Lisp side follows
the table, maps it writable and asks the C side to open the disk), presence
events for every present peer on time, amae_step codes 5 and 6 in the spec.

**Golden tests.** `tests/protocol/sim.py` hosts three copies of the module
in wasmtime with an owner that applies `tools/lineage.py`'s rules;
`tests/protocol/golden.py` checks the cycle with the lead, the CAS
decision, rejection with trust falling and forgiveness, a silent witness, a
halted leader, a migration of a copy between two steps (memory and debt
into a fresh instance) and three failing probations.

**Speed.** The first run on the machine failed after the planned lead
switch: graph, the new leader, received about one letter a second instead
of eleven, graph-b found it silent and took the machine over. The cause was
the protocol's step cost in graph's WAMR interpreter; wasmtime fuel showed
130 million instructions for a tick with nine records. The Amae runtime
copies a value whole whenever a variable or a parameter keeps it, the
protocol handed its whole lineage copy to rituals, and the runtime's heap
walks every block on each allocation. The copy now lives record by record
in notes and the view is worked out only when it grows; `protocol/alloc.c`
gives the module free lists by size class (request 8). A tick now costs a
median of 2.9 million instructions with 26 records, and the golden tests run
in three minutes instead of twenty.

**Machine.** Check 12 passed on the UEFI machine: rounds rebuilt time (author
graph, witness graph-b, after time handed the lead to graph), graph (author
graph-b, witness time, after graph handed the lead back) and graph-b (author
time, witness graph); every new generation greeted and passed probation.

**Mediation and gentle parting.** The two remaining mechanisms of design
6.18 are in the protocol. Before the lead opens a round, `part_reconcile`
says whether the target still holds the lead (with the disk and the
partition table) and must give it away first, or holds nothing and may be
stopped; the planned lead switch is now its "release". Takeovers ("leader
silent" LEAD records) are folded by `mediate_observe` from the lineage, with
the kernel that held the lead when it was first taken as the elder; when two
kernels keep taking it from each other the latecomer yields after three
looks (takeovers, and every 30 s without one) and the lead goes back to the
elder by a planned switch, and a latecomer that keeps taking it is parted,
which pauses rounds. graph's shell got `halt`, as time's has, so the machine
test can make graph and graph-b take the lead from each other. A build that
fails (a patch that no longer applies after the machinery changed, as the
planted SIPI did) aborts the round once with a wound to the kernel whose
builder failed; before, the author asked for it again on every step.

**Two fixtures that did not test what they named.** The rejection
scenario's third round rebuilt graph with `graph-rule` a second time, on a
source that already had it; the builders could not apply it, and before the
failed-build rule the author asked for it forever. A second, independent
change (`graph-tune`) takes that round. The masked spin of check 17 hung
only the second CPU, while the first went on running the protocol module,
so on the machine the new generation answered every ping and passed its
probation; milestone 1a failed it only because its scripted test had a
deadline. The hung CPU now holds the module, so the generation keeps
beating and stops answering letters, which is what check 17 describes.

**Two machine failures, two causes.** Power cut (check 14): after a cut
before probation ended, the machinery rolled the switch back at boot and
wrote a PROBATION record, the protocol counted the task as done and stayed
idle. A rollback written at boot judges nobody, so the task is now open
again and the round is redone. Redoing it exposed a fault of the harness:
the file behind guest memory survived the cut, and a kernel whose request
counter started over read the previous boot's answer from its build
mailbox. Power-on now starts with blank memory. Mediation on the machine
never yielded: the quiet looks were a time difference divided by 30 s,
which in Amae is a fraction, and the value read before the loop over the
lineage faded before it reached `mediate_observe`. The simulator's golden
test passed only because its lineage was short enough to stay within the
fade. Quiet looks are now counted whole, tick by tick, and recalled through
the loop; a simulator run with the machine's timings (400 s between
takeovers) yields 45 s after the third takeover and hands the lead back.
