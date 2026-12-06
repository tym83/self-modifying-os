# Self-modifying multikernel OS

A research operating system in which three kernels share one machine and, in
later milestones, rewrite each other. The design is in `docs/design.ru.md`.

Milestone 0 lays the ground: the machine is split into partitions, two kernels
run side by side and the third partition is reserved for the kernel written in
Amae.

- `time` (C, `kernels/time/`) owns CPUs 0 and 1 and COM1. It records every input
  in a journal, computes its state only by folding that journal and can replay
  the journal to the state hash it last published.
- `graph` (Lisp, `kernels/graph/`) owns CPUs 2 and 3 and COM2. Its work is an
  interaction net reduced by both CPUs through a lock-free queue; each CPU has
  its own heap and copying collector. It is compiled by `tools/lispc`, a Lisp
  compiler with its own x86-64 assembler that runs under SBCL.
- CPUs 4 and 5 and COM3 are reserved for the third kernel.

The kernels share no code except the handoff blob in `shared/handoff/`, the
only code allowed to start and stop CPUs. Their contracts (partition table,
letter rings, heartbeat, handoff calls) are in `shared/spec.md`.

## Building and testing

Builds and QEMU runs happen on a Linux stand, not on a workstation. The stand
needs gcc and binutils of Ubuntu 24.04, SBCL 2:2.2.9-1ubuntu2, QEMU 8.2.2,
xorriso and the Limine 11.4.1 binary release in `~/tools/limine-11.4.1`.

```sh
make            # build/selfos.iso with time, graph generation 1 and 2
make check      # shared bindings and invariant 2 on the images
tests/m0.sh     # milestone 0 acceptance test in QEMU (about 3 minutes)
```

## License

Apache License 2.0.
