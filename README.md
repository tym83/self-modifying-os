# Self-modifying multikernel OS

This is a research operating system in which several kernels share one machine and take turns rewriting each other to fit the user and the hardware. In every round one kernel is rebuilt while the other two stay unchanged: one writes the new version, the other checks it, and the new kernel is accepted only when both agree. There is no fixed arbiter anywhere in the system. The three kernels are written from scratch in different languages and are built on different ideas, so that the system does not drift into yet another Unix. The full design is in [docs/design.md](docs/design.md) (Russian: [docs/design.ru.md](docs/design.ru.md)).

## What works today

The first milestone tests the foundation: the machine can be split between kernels, the kernels exchange letters and watch each other, and a neighbour brings a failed kernel back. Two kernels already run side by side, and the third partition of the machine is waiting for a kernel written in the Amae language.

The time kernel (`kernels/time/`, C) owns CPUs 0 and 1 and COM1. It writes every external input to a journal and computes its state only from that journal, so after a failure it can replay the journal and reach the same state whose hash it published.

The graph kernel (`kernels/graph/`, Lisp) owns CPUs 2 and 3 and COM2. It computes by rewriting an interaction net: both CPUs take work from a shared lock-free queue, and each CPU has its own heap and garbage collector. The kernel is built by `tools/lispc`, a compiler that runs under SBCL and emits x86-64 machine code through its own assembler, with no C in between.

CPUs 4 and 5 and COM3 are reserved for the third kernel.

Milestone 0.5 gave both kernels a common minimum: a page allocator over their own partition, parallel work on two CPUs (the time kernel journals it and replays it), and a WebAssembly engine — wasm3 in the time kernel and WAMR in the graph kernel. A WebAssembly module can be stopped between steps on one kernel and continued on the other, and it reaches the same result as without the move.

Milestone 0.5 adds partition-private page allocators, journalled work on both
time CPUs, and freestanding wasm3/WAMR interpreters. Both kernels execute the
same Amae event contract. Modules move between engines with their full linear
memory and pending timers, requests and letters; successor recovery resumes
the last committed snapshot. Graph module steps are interaction-net work,
while time records snapshot inputs and replays module state from its journal.

The kernels share almost no code. The exception is the handoff code in `shared/handoff/`: it is the only code allowed to start and stop CPUs, and a separate script checks that. The contracts between the kernels (partition table, letter rings, heartbeat, handoff calls) are described in [shared/spec.md](shared/spec.md).

## See it run

[INSTALL.md](INSTALL.md) starts the research build of milestones 0 to 1B in a pod: from the catalog of Cozystack, with Helm in any Kubernetes, or on your own computer. A page in the browser shows the consoles of the kernels and every round of rebuilding. It needs no hardware virtualization.

## Building and testing

Builds and QEMU runs happen on a Linux stand, not on a workstation. The stand needs gcc and binutils from Ubuntu 24.04, SBCL 2:2.2.9-1ubuntu2, QEMU 8.2.2, xorriso, and the Limine 11.4.1 binary release in `~/tools/limine-11.4.1`.

```sh
sh tools/build-wasm-host.sh  # pinned engines and WABT, on Linux only
nice make -j4              # build/selfos.iso: time and two graph generations
nice make -j4 check        # shared definitions and invariant 2
tests/m0.sh                # milestone 0 acceptance
tests/m05.sh               # all seven milestone 0.5 checks, including m0
```

The acceptance test checks everything from outside the guest: the serial port output, CPU state through QMP, and memory snapshots.

The milestone 0.5 host conformance tools are built on the same Linux stand with
`sh tools/build-wasm-host.sh` (CMake and curl required). Pins: wasm3 commit
`28ecb9af6d2040e474a70f7cb7f43666740141fb` (0.9.2), WAMR classic interpreter
release `WAMR-2.2.0` (commit `217ba3b10c41036f0e9727aa93c2a164dba35e5c`), and
WABT `1.0.36`. See [shared/wasm/README.md](shared/wasm/README.md) for executable
paths and configuration. Kernel images embed 35 conformance modules (95 cases),
including 37 exact f64 checks. The serial observations are compared against
`expected.json` outside the guest. Native imports, memory quotas, live page
permissions, journal replay and bidirectional migration have separate external
oracles. The bounded snapshot transport and its writer permissions are defined
in [shared/spec.md](shared/spec.md); stand evidence is recorded in
[docs/briefs/m05-log.md](docs/briefs/m05-log.md).

## License

Apache License 2.0.
