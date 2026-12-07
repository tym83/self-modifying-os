# Self-modifying multikernel OS

This is a research operating system in which several kernels share one machine and take turns rewriting each other to fit the user and the hardware. In every round one kernel is rebuilt while the other two stay unchanged: one writes the new version, the other checks it, and the new kernel is accepted only when both agree. There is no fixed arbiter anywhere in the system. The three kernels are written from scratch in different languages and are built on different ideas, so that the system does not drift into yet another Unix. The full design is in [docs/design.md](docs/design.md) (Russian: [docs/design.ru.md](docs/design.ru.md)).

## What works today

The first milestone tests the foundation: the machine can be split between kernels, the kernels exchange letters and watch each other, and a neighbour brings a failed kernel back. Two kernels already run side by side, and the third partition of the machine is waiting for a kernel written in the Amae language.

The time kernel (`kernels/time/`, C) owns CPUs 0 and 1 and COM1. It writes every external input to a journal and computes its state only from that journal, so after a failure it can replay the journal and reach the same state whose hash it published.

The graph kernel (`kernels/graph/`, Lisp) owns CPUs 2 and 3 and COM2. It computes by rewriting an interaction net: both CPUs take work from a shared lock-free queue, and each CPU has its own heap and garbage collector. The kernel is built by `tools/lispc`, a compiler that runs under SBCL and emits x86-64 machine code through its own assembler, with no C in between.

CPUs 4 and 5 and COM3 are reserved for the third kernel.

The kernels share almost no code. The exception is the handoff code in `shared/handoff/`: it is the only code allowed to start and stop CPUs, and a separate script checks that. The contracts between the kernels (partition table, letter rings, heartbeat, handoff calls) are described in [shared/spec.md](shared/spec.md).

## Building and testing

Builds and QEMU runs happen on a Linux stand, not on a workstation. The stand needs gcc and binutils from Ubuntu 24.04, SBCL 2:2.2.9-1ubuntu2, QEMU 8.2.2, xorriso, and the Limine 11.4.1 binary release in `~/tools/limine-11.4.1`.

```sh
make            # build/selfos.iso: the time kernel and two generations of the graph kernel
make check      # checks the shared definitions and that only the handoff code starts CPUs
tests/m0.sh     # milestone 0 acceptance test in QEMU, about three minutes
```

The acceptance test checks everything from outside the guest: the serial port output, CPU state through QMP, and memory snapshots.

The milestone 0.5 host conformance tools are built on the same Linux stand with
`sh tools/build-wasm-host.sh` (CMake and curl required). Pins: wasm3 commit
`28ecb9af6d2040e474a70f7cb7f43666740141fb` (0.9.2), WAMR classic interpreter
release `WAMR-2.2.0` (commit `217ba3b10c41036f0e9727aa93c2a164dba35e5c`), and
WABT `1.0.36`. See [shared/wasm/README.md](shared/wasm/README.md) for executable
paths, configuration and the limits of the host tests. Kernel images now embed
wasm3 and WAMR with freestanding support and run a bulk-memory boot probe. The
full milestone 0.5 conformance and migration acceptance is still in progress.

## License

Apache License 2.0.
