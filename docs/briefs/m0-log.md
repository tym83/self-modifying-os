# Milestone 0 work log (append-only)

## 2026-12-06

### Scope changes received during the work
- Letter header gained `kind` (0 system, 1 protocol/Amae); payload is opaque, up to 4096 bytes.
- Full ring: the sender never spins; the receiver bumps `space_notices` and sends an IPI to the sender's wake CPU.
- Third kernel is Amae and joins later: two kernels in milestone 0, partition `table` (CPUs 4-5, COM3) reserved and empty, `graph` is the designated successor, confirmation by the third kernel is skipped only while its partition is `PART_EMPTY` (shared/spec.md sections 3 and 5).
- No Rust, no Zig: `graph` is written in Lisp and compiled by our own compiler (`tools/lispc`, under SBCL 2:2.2.9-1ubuntu2) that emits x86-64 through its own assembler. Runtime, collector, rings, CRC32C and the reducer are Lisp; hand-written instructions are only the entry, interrupt and LGDT stubs (`kernels/graph/stubs.lisp`). Letters, CRC and the partition table are reimplemented in Lisp; the handoff blob is called through a SysV shim (`%HANDOFF`).
- WebAssembly engine of `graph` later: WAMR classic interpreter linked as C, noted in shared/spec.md.

### Problems found on the stand and how they were fixed
- INIT to the BSP runs the firmware reset path: the BSP is restarted through the warm-reset vector (BDA 0x467, CMOS 0x0F = 0x0A) and parked through the same path with a `cli; hlt` stub.
- The firmware leaves the 8259 PIC routing the PIT to vector 8 of the BSP; time took it for a double fault. Both PICs are masked at cold boot.
- Lisp bindings named a structure's size `+so-x-size+`, which collided with fields called `size`; partition records were read with a 32-byte stride. Sizes are now `+sizeof-so-x+` and the generator rejects collisions.
- `graph` mapped 4 KiB pages over its own 2 MiB-mapped partition, so `pte-4k` used a code page as a page table. Regions inside the own partition are skipped.
- Characters typed on COM2 entered the net as agents through a port, and pending agents of a port are unordered (Treiber stack). Lines are now assembled in raw memory by the first CPU and enter the net as one agent.
- QEMU TCG acts on an INIT to a CPU halted with IF=0 only when another wake-up arrives; the takeover reported `start rc=1` while the BSP sat halted for 10+ s. The handoff now sends the BSP one SIPI after INIT (ignored by a BSP on hardware), polls the PM timer with pauses between reads, and waits up to 10 s. Accepted blob: 09e9078fc371b7345b5c38c30a8f61e4136c6154014a9a4ab8b5aaea4175021c.

### Result
`tests/m0.sh` on the stand VM (tenant-selfos): 10/10 checks passed.
