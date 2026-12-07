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
