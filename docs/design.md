---
title: Build an OS from three kernels that take turns rewriting each other for the user and the hardware
status: accepted
tier: 2
authors: Timur Tukaev, Claude
reviewers:
  maintainer: agent agent-proof:maintainer
  sre: agent agent-proof:sre
  security: agent agent-proof:security
  buyer: agent agent-proof:buyer
  red-team: agent agent-proof:red-team
  ux: agent agent-proof:ux
review-closes: 2026-12-13
---

# A self-modifying OS built from three kernels

## 1. Summary

A conventional operating system is the same on every machine. People write it, it supports only the hardware someone has written a driver for, and the user adapts to it: they learn commands and sort files into folders. We're building a research system that works the other way round. It installs from live media, studies the machine and grows its own build for it, and then keeps rewriting itself for the user's work and for whatever hardware gets plugged in. The user never sees a command line or a file system: they phrase a request and get a result. Inside, three OS kernels take turns rebuilding each other, and at any moment two of them stay unchanged, so one bad change can't break the whole system.

This is a research project, not a product for mass installation. Its job is to show that such a system works on a real machine and passes the scenarios in section 12. Support, certification and protection against a targeted attack on a kernel are out of scope.

## 2. Glossary

- **Kernel**: an operating system kernel (all three kernels are written from scratch and are fundamentally different, see section 6.0) that runs in its own partition of the machine. Processor cores are always called **CPUs** in this document, so they're never confused with OS kernels.
- **Partition**: the part of the machine given to one kernel: CPUs, a memory region and devices. Partitions don't overlap, except for the letter pages.
- **Seed**: the image on the installation media: a kernel, boot drivers, a compiler, three small language models, the kernel protocol and a documentation corpus. The installed system grows from the seed.
- **Generation**: a built and accepted version of one kernel together with its bootloader, protocol and tests.
- **Lineage**: the chain of generation records. Each record says which generation the new one descends from, who wrote it, for which task, who voted and what the measurements were. Every record contains the hash of the previous one.
- **Round**: one step of self-modification, in which one kernel is rebuilt and the other two stay unchanged.
- **Cycle**: three consecutive rounds in which each of the three kernels is rebuilt once.
- **Round target**: the kernel being rebuilt in this round. The target doesn't vote.
- **Author**: the unchanged kernel that writes candidates for the target's next generation with its model.
- **Witness**: the second unchanged kernel. It writes no code. Instead, it builds the candidates independently, runs its own tests on them, picks the best one and votes.
- **Lead kernel**: the kernel that currently serves the user and runs the machine. It holds the screen, the keyboard, the disk with the store, the network, the partition table and the IOMMU. Any kernel except the round target can be the lead.
- **Standby**: a non-lead kernel assigned to take over the machine if the lead stops responding.
- **Quorum**: the two-out-of-three rule. A new generation is accepted only if both the author and the witness agree, and their models come from different families.
- **Probation**: one hour of the user's working time after a switch, during which the new generation has to show it works no worse than the old one.
- **Letter**: a message between kernels sent through a shared memory page. The neighbour learns that a letter has arrived from an inter-processor interrupt (IPI).
- **Safety invariants**: a short list of rules checked by a deterministic program rather than a model (section 6.7). They can be changed only unanimously and with the user's confirmation.
- **Amae**: our esoteric language of "computation between souls" (repository tym83/amae). It has consent (`consent`, `together … apart`), computed trust, wounds and forgiveness, letters and a lineage of generations. The kernel protocol is written in it.
- **Soul style**: in Amae, the way a soul forms relationships (anxious or self-sacrificing, for example). Trust thresholds and the reaction to wounds depend on the style.
- **Seed (in Amae)**: the previous generation of the compiler, which builds the next one. A new language feature is first explained to the seed in words it already understands.
- **Canvas**: the only interface surface, where the results of the system's work appear.
- **Object store**: the replacement for the file system. It holds objects without folders, each with a record of the prompt and the generation that created it.

## 3. Context and problem

Today an operating system has three fixed parts. The first is the code: people write the kernel and drivers, and a device nobody has written a driver for simply doesn't work. The second is the shape: the system is built the same way on every machine and for every user, even though one person edits video all day and another compiles code. The third is the interface: the user learns commands, paths and programs to tell the machine what they want.

Language models already write working kernel and driver code, read documentation and work out unfamiliar protocols. That means all three parts can become movable: the system writes missing drivers itself, reshapes the kernel around its owner's work and understands requests in human language.

Now is the time to do this because we have three things to build on. The first is the multikernel project for Linux (Multikernel Technologies, kernel mklinux 7.0.14-mk6 of 2026-12-01, tools `kerf` and `kmorph`). It showed in practice that several kernels can run on different CPUs of one machine and hand it over to each other in a second without a reboot. We take no code from it, only the proof that the mechanism works on x86. The second is language models that write kernel code in Lisp and C, while our Amae language is gaining kernel-level features, so three minimal kernels written from scratch cost weeks rather than years. The third is Amae itself, which already has a protocol for consent, trust and lineage and has been tested on a live cluster in Amaenetes.

The main danger of a self-modifying system is that one bad change breaks it entirely and nobody is left to fix it. Hence the three-kernel design, in which the kernel being changed is always surrounded by two unchanged ones.

## 4. Goals and non-goals

### Goals

1. The seed installs from a USB stick onto an x86 machine, identifies its hardware and builds a system for it that boots and sees the network and the disk. Three installations on machines with different hardware produce three different builds.
2. The system attaches a device that has no driver in any known OS or in the models' training data, and completes a user task with it.
3. All three kernels are rewritten in turn, including the lead. While a kernel is being rebuilt, the user keeps working and loses no input.
4. A bad generation is rejected by the quorum or rolled back during probation, including when it hangs or refuses to obey, and the system stays operational. The standby handles a crash of the lead kernel.
5. The user completes every task in section 12 with prompts alone, without a command line or paths.
6. The system converges neither to Unix nor to itself: every cycle applies at least three different techniques, the distance from Unix (section 6.12) doesn't shrink from cycle to cycle, and the three kernels stay fundamentally different (section 6.0).
7. The shell and the user's programs move from kernel to kernel while running: a kernel switch or crash doesn't interrupt the user's work (section 6.6).

### Non-goals

- POSIX and Linux compatibility, either inside the kernels or for the user. Linux serves only as a reference corpus for the models.
- Broad hardware support in the first version. The seed knows only virtio, AHCI, NVMe, e1000, xHCI, a simple framebuffer, the serial port, ACPI and the IOMMU; the kernels write everything else themselves.
- A GPU for model computation: the models are small and run on the CPU through ggml, and the integrated graphics drive the screen.
- Architectures other than x86-64 in the first version. Raspberry Pi and ARM come in the next version.
- Several users on one machine, and remote login.
- A windowed desktop, a file manager and a command line, including a hidden "debug" one on the installed system. Diagnostics go through a report requested by prompt, the serial port and pstore records (section 11).
- Protection against a targeted attack from inside a kernel that has already taken control. Without a hypervisor it can't be provided, and this risk is accepted (section 10).
- Cloud models. All models run on the machine itself.

## 5. User stories

1. As the owner of a new machine, I insert the media, answer a couple of questions by voice or text in my own language, and half an hour to an hour later I have a system built for my machine.
2. As a user, I write "make me a workout tracker", and a day later "add a weekly chart", and the program appears on the canvas and persists across power cycles.
3. As a user, I ask "find the email to Andrey I wrote on Tuesday" and get it without searching through folders.
4. As a user, I plug in an unfamiliar device and ask the system to do something with it. The system writes a driver for it and completes the request, and while it works, it shows which stage it's at.
5. As a user, I edit video for a week and compile code the next week. The system notices and rebuilds the kernels so that my tasks run faster.
6. As a user, I do nothing when a new kernel generation turns out worse than the old one: the system brings back the old one by itself.
7. As a user, I say "don't change until Friday" before an important meeting, and the system starts no rounds until Friday.
8. As a user, I say "delete the emails to Andrey", see exactly what will be deleted, confirm, and later I can say "put it back the way it was".

## 6. Proposal

### 6.0. The three kernels

All three kernels are written from scratch, and each is built on its own model of computation. The difference is designed in from day one instead of waiting for rounds to pull apart the builds of a common ancestor. This way the models check each other from different positions from the very start, and the diversity archive gets three different starting points.

**The graph kernel** (Lisp). The entire state of the kernel and its programs is a graph of interaction nets (Lafont's interaction nets). Computation is local rewriting of node pairs. These rewrites don't depend on each other, so they spread across all CPUs of the partition by themselves, without threads or locks. A process in this kernel is a subgraph, and a system call is a special kind of node that the kernel rewrites into a hardware access. The kernel is written in a subset of Common Lisp, like the kernels of the Lisp machines, Movitz and Mezzano. A small Lisp compiler runs under SBCL at build time and emits x86-64 machine code directly through its own assembler, with no intermediate C, so the graph kernel shares neither a compiler nor its habits with the time kernel. The runtime (cells, symbols, closures, garbage collection in the partition's memory, atomic queue operations) is also written in Lisp; only the entry point and the interrupt entry stay in assembly. Each of the kernel's two CPUs has its own heap, and active pairs move between CPUs by copying through a work queue, so garbage collection on one CPU doesn't stop the other.

**The relations kernel** (Amae). Processes, devices and CPUs are souls in the Amae language, and everything the kernel does is their relationships. Memory and CPU time are allocated by stable matching (Gale–Shapley) and by the consent of both sides, the scheduler relies on trust earned through history, and a hung program receives a wound rather than a stop signal. The kernel's state is subject to Amae's memory fading: it persists as long as relationships sustain it. The kernel is written in our Amae language, and for this the language gains kernel-level features: running without an operating system, access to device registers and ports, interrupts as events delivered to souls, page allocation and linking with C code. The Amae project builds these features under a separate design; the kernel itself is written here. Each of the partition's two CPUs runs its own Amae world with its own runtime and heap, and souls on different CPUs talk only through letters, over the same rings the kernels use between themselves; the kernel has no shared structures and no locks. Our own WebAssembly interpreter written in Amae is slower than third-party ones, so the relations kernel takes the lead role only if it measures within 16 ms per shell event. The matching of roles to kernels decides this, not a separate rule.

**The time kernel** (C). Execution is fully deterministic: everything that comes from outside (input, interrupts, time, device responses) is recorded in a journal and fed to programs as events at known points. Any kernel state can therefore be restored by replaying the journal from the right point, and the system can be wound back by a minute or by a day. The journal doesn't grow without bound: every few thousand entries the kernel saves its state, together with the snapshots of its WebAssembly modules, as a checkpoint, and the journal continues from it. Replay starts from the latest checkpoint, and the previous checkpoint is kept with its part of the journal, so the state can always be wound back past the last one. This kernel suits the lead role and failure investigation well: it can show exactly what happened before a crash.

The three kernels deliberately share very little, and what they share is contracts, not code:

- the letter and heartbeat format (section 6.4) and the partition table (section 6.3);
- the handoff code, which starts and stops the neighbours;
- execution of WebAssembly modules, which the shell and the user's programs run on;
- the common minimum for self-modification: allocate memory, start parallel work, read the store, run the compiler and the ggml model inference library;
- the kernel protocol in Amae.

Everything else (the memory model, scheduling, permissions, drivers) belongs to each kernel, and rounds change it independently.

### 6.1. What the user sees

When the system boots from the media, the screen shows the canvas and a prompt line. The seed's model recognises the user's first sentence in any of the supported languages and continues in that language. The system describes what it found on the machine and asks only what it can't find out by itself: the network connection and consent to wipe the disk. If the disk already holds an object store, the first screen offers two separate actions: "grow the system again and keep the data" and "wipe the disk". The models are already in the seed, so right after installation the system is ready both for the user's work and for rounds.

From then on the user has only the prompt (text or voice) and the canvas. The result of any request appears on the canvas: a document, an image, a table or a program with its own interface. Everything created is saved to the object store and can be found by asking. There's no command line, no paths and no windows.

Each request on the canvas has four states, and each state has its own look:

- **Running**: the stage of work ("identifying the device", "writing a driver, candidate 2 of 4"), the elapsed time and a cancel button.
- **Done**: the result.
- **Failed**: what happened, why, and what can be done next, for example "the device was unplugged during the work; plug it in again and I'll continue".
- **Needs clarification**: a follow-up question, when the model isn't sure it understood the request.

The state of self-modification is always visible in a corner of the canvas: whether a round is running, which generation is on probation, and how long the current round still needs. The system shows the details on request ("what have you changed in yourself"): generations, their tasks, authors and measurement results.

The user controls self-modification with prompts:

- "don't change until Friday": no new rounds start before the given date, and a running round finishes without a switch;
- "not now": the lead kernel switch is postponed until the user stops working;
- "put it back the way it was yesterday": the system rolls all kernels back to the last cycle accepted before that time;
- "don't record what I do" and "don't go online": these turn off the activity journal and the system's network requests (section 6.9).

For the case when prompt understanding itself is broken, there's an action that needs no model: holding Esc during boot makes the system boot the previous cycle. The rules that guarantee the user can get into and out of programs are described in section 6.16. If nothing boots, the user boots from the media.

Deleting and overwriting objects always requires confirmation: the canvas shows which objects the request will affect and waits for a "yes". A deleted object is hidden and kept for another 30 days, so "put it back the way it was" restores it.

### 6.2. The seed and installation

The seed contains:

- the first generations of the three kernels (section 6.0) with the drivers from the non-goals list;
- the Lisp, C and Amae compilers, built to run inside our kernels, the kernel sources and the reproducible build tools;
- the WebAssembly runtime and the ggml model inference library, in versions for each of the three kernels;
- three small language models from different families, one per kernel, which run on the CPU through ggml;
- the kernel protocol in Amae and the handoff code (section 6.3);
- the interface shell as a WebAssembly module (section 6.16);
- a documentation corpus: hardware specifications, Linux and BSD driver sources as examples, and a collection of material on systems not built like Unix (section 6.12);
- a manifest with SHA-256 hashes of everything listed above, including the weights of the three models. The manifest is signed, and the signature is checked when the seed boots.

Installation goes like this. The seed boots with one kernel, probes PCI, USB and ACPI, takes an inventory of the machine and divides it into three partitions (section 6.3). It builds three kernels for that inventory: each includes only the drivers it needs, with settings tuned for the machine's CPU and memory. The three first generations are deliberately different (section 6.12). The seed writes them to disk together with the lineage and the bootloader, and the machine then reboots into the installed system.

During installation the system makes do with the seed's drivers; the kernels write new drivers later, in rounds. If none of the seed's drivers fits the network card, installation still completes: the models are in the seed, and rounds don't need the network. The system reports on the canvas that the network card doesn't work yet and writes a driver for it in its first round, using the machine inventory and the documentation corpus (section 6.10). Until then, only online documentation search and new seed downloads are unavailable.

The seed stays on the media as the last line of recovery: if all three kernels degrade over time, the system can be grown again and the object store is kept. The system downloads new seed versions itself and, at the user's request, writes them to a different medium rather than over the old one, so the previous seed stays intact. The old seed checks the new seed's signature with the project's public key built into it. The new seed can read a store created by the old one (section 6.13).

### 6.3. Machine partitions and the lead kernel

The machine is divided into three partitions without a hypervisor: each kernel boots on its own CPUs and in its own memory region, and devices are bound to partitions through the IOMMU. A hypervisor under the kernels would become a permanent arbiter, and the system must have no such component. The lead kernel creates and changes the partitions. The partition table is a small shared table in a format all three kernels understand: CPUs by APIC ID, physical memory ranges, devices by PCI address. Before every change, the lead kernel checks the table for overlapping CPUs, memory and devices. To start a neighbour, the lead kernel places its image in the memory of its partition and wakes its CPUs with an INIT and SIPI sequence and a small startup stub. This is done by the **handoff code**, a small program shared by all kernels and the only one allowed to send INIT and SIPI (invariant 2). The standby uses the same code to take the machine over from a crashed kernel.

The lead kernel holds the user's devices, the store and the IOMMU. When the lead role moves to another kernel, the device tree, IOMMU programming and the user's devices move with it.

Partition resources depend on the role and change between rounds through the partition table:

| Role | CPUs | Memory |
|---|---|---|
| Lead | half | 8 GB |
| Author (round steps 2–3) | a third | memory for its model plus 8 GB |
| Witness (round step 4) | a third | memory for its model plus 8 GB |
| Target, and non-lead outside a round | 2 CPUs | 4 GB |

The user's screen runs on the integrated graphics, which always belong to the lead kernel, while the author's and witness's models run on the CPUs of their partitions through ggml. The author and the witness never hold their models in memory at the same time: after step 3, the author unloads its model, and the protocol hands the freed memory to the witness through the partition table, as invariant 3 requires. No devices move between partitions during a round. The requirements for the first machine follow from the table: enough CPUs and memory to give half the machine to the lead kernel and a third each to the author and the witness together with their models, integrated graphics for the screen, and a separate USB controller on a PCIe card for unfamiliar devices (section 6.10). The exact CPU and memory figures come from a measurement at the start of milestone 2 (section 16, question 1).

### 6.4. Letters

Letters get their own memory pages: each pair of kernels has two ring buffers, one in each direction, and each buffer sits on its own pages. The sender maps its buffer for writing, the receiver maps it read-only. Every letter carries a sequence number, a protocol version and a checksum. A receiver that sees a wrong checksum or a broken sequence treats the buffer as corrupted, reports this to the third kernel over another buffer and resets the corrupted buffer with the reset protocol.

Each kernel sends its neighbours a heartbeat once a second. Five missed heartbeats in a row mean the kernel has gone silent.

### 6.5. The rebuild round

A round starts when the queue holds an improvement task (section 6.9), the user hasn't frozen the system, no generation is on probation and no unfamiliar device is currently being attached. The round steps and the time limit for each:

| Step | What happens | Limit |
|---|---|---|
| 1. Roles | The target is chosen in rotation, taking the task into account. The author is picked from the two unchanged kernels by stable matching of tasks to kernels (section 6.18), and the remaining one becomes the witness. If the target is currently the lead, the lead role first moves to another kernel (section 6.6). | 5 minutes |
| 2. Writing | The author receives the task, the target's sources and its lineage, and writes three to eight candidates under different constraints and stops after three once one of them passes the checks (section 6.12). The kernel is rebuilt entirely from source. | 2 hours |
| 3. Author check | The author builds the candidates with a reproducible build and runs them in the QEMU emulator inside its partition. The emulator runs without hardware virtualisation, because invariant 2 forbids VMX mode. | 1 hour |
| 4. Witness check | The witness receives all the candidates, not only the best one. It builds them, compares its images with the author's byte for byte, checks the safety invariants (section 6.7), runs the regression corpus and its own tests, picks the best candidate and votes. | 2 hours |
| 5. Switch | If both agree, the handoff code stops the target's CPUs and starts the new generation in its partition. | 5 minutes |
| 6. Probation | The neighbours watch the new generation (section 6.8). | 1 hour of the user's working time |

If a step exceeds its limit, the round is aborted, the reason is recorded in the lineage, and the kernel that ran over gets a wound: the author for steps 2–3, the witness for step 4. Waiting for the user to pause before a lead switch doesn't count toward the step 1 limit. After three aborted rounds in a row, no new rounds start for six hours. Two rounds never run at the same time.

To keep step 4 within its limit, the regression corpus is compacted after every cycle: candidates that are rejected by the same checks as entries already in the corpus are removed, and the remaining tests run in parallel. Diverse double-compiling of the build tools runs only in rounds where the build tools have changed. The time of step 4 on the minimum machine from section 6.3, with a corpus of 100 and of 1,000 entries, is measured at milestone 1. At every moment of a round, two kernels are unchanged. Over a full cycle all three kernels are rebuilt, and no kernel stays unchanged forever.

**Reproducible build.** So that the witness can compare images byte for byte, the build pins `SOURCE_DATE_EPOCH`, `KBUILD_BUILD_TIMESTAMP`, `KBUILD_BUILD_USER`, `KBUILD_BUILD_HOST`, build paths and file order, turns off structure layout randomisation, and signs modules with the generation key rather than a random build key. Modules are signed with the key of the kernel that built the image, so images are compared without signatures (`diffoscope`). The witness builds with the same toolchain as the author. When the toolchain changes, the witness rebuilds it with an independent compiler from the seed, which rounds never change, and compares the results (Wheeler's diverse double-compiling). This way the comparison protects against both a substituted image and a backdoor in the compiler.

**Tests outside the candidate.** The target's tests and the regression corpus live in the lineage, not in the candidate's sources. The corpus only grows: every rejected candidate goes into it with the reason for rejection, and every later generation of the witness must reject it. A candidate that changes the tests without a task to change the tests is rejected.

### 6.6. Lead kernel switch and the standby

**Planned switch.** Before the lead kernel becomes a target, the user's devices move to the standby through the IOMMU, and the shell and programs keep running on it (see "The shell on any kernel" below). The pause on the canvas is at most one redraw, and while the controllers move, input accumulates in the shared context area.

**Lead crash.** One of the non-lead kernels is always assigned as the standby and keeps a copy of the partition table in memory. If the lead goes silent, the standby stops the lead's CPUs with the handoff code and takes its devices and memory; the shell and programs keep running on the standby without a restart (section 6.6, "The shell on any kernel"). In the multikernel project, such a handoff takes about a second. The standby then starts the previous generation of the crashed kernel in the freed partition. Only the standby performs the rollback, and the third kernel confirms it, so two neighbours never roll back the same kernel at once.

The lead's heartbeat travels two ways: as letters and as a separate counter word on its own page. The standby takes over the machine only if the lead is silent on both paths and the third kernel can't hear the lead either. A lead that beats but has answered none of the requests forwarded to it for two minutes counts as silent too: a forwarded request is given up after five minutes with an error, so requests to a deaf lead don't pile up, and the standby replaces such a lead on the same terms. If the third kernel itself doesn't respond, the standby acts alone. If the standby is currently rebooting as a round target or is itself silent, the third kernel becomes the standby. After the machine passes to the standby, the kernel started in the freed partition is assigned as the new standby. If the same kernel crashes three times within an hour, the system stops rolling it back, freezes rounds and reports on the canvas that the cause is probably hardware.

During a switch, user input is buffered on separate pages sized for 30 seconds of voice and text.

**The shell on any kernel.** The shell and the user's programs are WebAssembly modules, and their state (linear memory and stack) doesn't depend on which kernel runs them. That's why they move between three completely different kernels without a restart. The shell always runs as two instances: the primary on the lead kernel and the backup on the standby. The primary first writes each event (a key press, a phrase, a model response, a canvas change) to the journal in the **shared context area**, a set of separate memory pages visible to all three kernels. The backup applies the event right away and keeps the same canvas in an off-screen buffer. The shared area holds the shell's event journal, snapshots of open programs, the tail of the store journal not yet written to disk, and the current conversation with the model. Its records carry sequence numbers and checksums; the backup discards a corrupted record and asks for it again.

If the lead kernel crashes or leaves for a rebuild, the standby takes the screen, keyboard and disk controller, shows its ready canvas buffer and flushes the tail of the store journal to disk. The backup instance becomes the primary, and a new backup starts on the third kernel right away. At worst the user sees one missed redraw, and no input is lost, because it lives in the shared area rather than in the memory of the crashed kernel. A planned lead switch takes the same path, so it no longer needs to wait for the user to pause.

### 6.7. Safety invariants

The kernels rewrite everything, including the voting protocol, so the system rests on a short list of rules checked by a deterministic program rather than a model:

1. The IOMMU is on, and every device is bound to exactly one partition.
2. A candidate doesn't access physical memory outside its partition and the letter pages, and can't block its own stop. The static check rejects mapping foreign physical addresses; ad hoc writes to page tables and to CR3 outside the memory subsystem; sending INIT and SIPI outside the handoff code; starting kernels outside the protocol; entering VMX and SVM modes (including `clgi`); GETSEC; writes to IA32_APIC_BASE and to the x2APIC ICR register outside the handoff code; writes to EFI variables outside the boot slot protocol; and writes to firmware flash. The exception for the handoff code is granted by the hash of the accepted version of that code, not by its location in the sources. Writes to MSRs are checked against an allowlist, not a denylist. Because a call's name is easy to hide, the static check is backed by a dynamic one: at step 4 the witness runs the candidate in an emulator with the same CPU feature set (CPUID) as the machine and traces memory accesses, MSR writes and privileged instructions; any violation rejects the candidate. The most dangerous CPU features are closed off at the firmware level: hardware virtualisation (VT-x or AMD-V) and SMX are turned off in the machine's BIOS settings, and the firmware locks them until reset, so no kernel can enter VMX, SVM or GETSEC, however its code is written. This is a requirement on the machine, not on the software.
8. **The scope of changes matches the task.** Each task class has a list of code areas a candidate may change. The protected areas are: the kernel protocol, the handoff code, the partition table, the shared context area (section 6.6), the network, the store together with its read-write program, the bootloader, the invariant checker, the tests and the tools that run them, the interaction-rule tests from section 6.16, and the area list itself. An area includes everything it calls, following the call graph, so changing a shared helper function that the protocol calls is also a change to a protected area. A candidate that changes a protected area without a user task of that class is rejected, whether or not the tests pass. In addition, the regression corpus contains a protocol latency test under load, so a scheduler that starves the protocol threads won't pass. The shell code itself isn't a protected area: the model may propose any rework of it, and only the rule tests are protected.
3. The partition table changes only through the protocol.
4. A new generation is accepted by the votes of two different kernels, the round target doesn't vote, and the author's and witness's models come from different families. The family is determined by the hash of the model weights and the list in the seed manifest, not by the kernel's own claim: before the vote, the neighbours hash the weights loaded into the voter's memory themselves and record the hash in a signed lineage record.
5. The regression corpus never shrinks, and the tests don't live in the candidate's sources.
6. A kernel doesn't open inbound network connections.
7. All models run locally.

The invariant checker is a separate program with its hash in the lineage, not part of a kernel. It parses the candidate's sources, its build settings, the symbol table of the built image and the emulator trace. Both the witness and the lead kernel (if the lead isn't the author) run it, and the hash of its output is written to a signed lineage record and verified by the third kernel. Rounds rewrite the checker too, but changing the invariants, the area list or the checker, as well as any task on a protected area, requires the consent of all three kernels and the user's confirmation outside the running system. The user boots from the seed media, the seed shows what exactly is changing, and the user confirms the change with a code from the screen. The seed lives outside the system, and no kernel can tamper with what it shows. Until confirmation arrives, the change isn't applied. The lead kernel can't be the author in a round whose task touches a protected area, and the task class of a prompt is determined by a deterministic parser, not by the model. The system doesn't accept tasks on the protected areas of invariant 8 from model output: only the user can set such tasks.

9. The shell follows the interaction rules from section 6.16.

This leaves no fixed point inside the system: the kernels, the protocol and the rules all change. The final word on the most dangerous changes stays with a human.

### 6.8. Probation and rollback

The new generation is watched by its neighbours, not by itself. The round's witness takes the measurements: it runs a held-out workload that wasn't in the task data on the new generation and compares the result with the old generation and with the generation from one cycle back. A difference counts only if it shows up in at least five runs, is significant by the Mann–Whitney test (p < 0.05) and exceeds 5%. This way an identical generation passed off as new is neither rolled back nor rewarded.

The neighbours roll the new generation back if it stays silent for five seconds, if its measurements are significantly worse, or if the invariant checker finds a violation in its running image. Rollback doesn't need the consent of the kernel being rolled back: the standby stops its CPUs with INIT through the handoff code and loads the previous generation into the partition, and the third kernel confirms the rollback. Ways to block INIT (VMX and SVM modes, disabling the local APIC, GETSEC) are forbidden by invariant 2. If INIT still has no effect within 10 seconds, the standby writes a "roll back" mark into the target's slot with the same two-slot write and resets the whole machine through the ACPI reset register, which works at the chipset level and doesn't depend on the kernels. After the reset, the bootloader sees the mark and starts the previous generation (section 6.15), even if the generation being rolled back has already passed probation. A rollback must complete within 30 seconds of the decision, and within 2 minutes when it goes through a machine reset.

In addition, once a minute the neighbours compare the hash of each other's code and page tables with the image from the lineage: they can physically read a neighbour's memory. This read is the only exception to invariant 2. Only protocol code from a protected area performs it, and only to read code and page tables. A mismatch means the kernel was rewritten while running, and it triggers a rollback.

### 6.9. Observing the user and improvement tasks

The lead kernel keeps a journal: the user's requests, response times, errors, CPU, memory, disk and network load, and attached devices. Before writing, a deterministic filter with a verified set of patterns strips passwords, keys and card numbers from the journal; task texts, lineage records and console events pass through the same filter. The journal is kept for 90 days and never leaves the machine. The user turns it off with the prompt "don't record what I do".

Once an hour, the lead kernel's model condenses the journal into improvement tasks, for example "compilation takes more than half of working time; the scheduler often switches between build tasks". Every task has a measurement that will show whether things got better. Text from user objects, documentation and device descriptors reaches the model only as data in a separate escaped block, and tasks on protected areas aren't accepted from model output (section 6.7).

The system's network requests (downloading new seed versions and searching for documentation) are listed on the canvas on request ("where do you go online"), and the user turns them off with the prompt "don't go online". A download resumes from where it broke off, makes no more than ten retries with growing backoff and shows its progress on the canvas.

### 6.10. Drivers for unfamiliar hardware

When a device without a driver appears, the system:

1. binds it to a kernel that is neither the author nor the witness: the target of the running round or, if no round is running, a non-lead kernel; no new rounds start while the device is being studied. The IOMMU hands a partition only a whole PCI function, and USB devices sit on a shared controller together with the user's keyboard. So for unfamiliar USB devices the machine needs a separate USB controller (a PCIe card) that always belongs to a non-lead kernel, and a PCI device that shares an IOMMU group with the lead's devices is studied only after the whole group has been moved;
2. identifies it by its IDs and descriptors and looks for documentation and drivers in the corpus and online;
3. if a driver for a similar device exists, adapts it; if not, probes the device's registers and protocol in an isolated kernel, recording how the device responds;
4. writes the driver as a round task and tests it on the device itself;
5. once the generation is accepted, hands the device and its driver to the lead kernel.

If the device crashes a kernel during probing, only a non-lead kernel goes down, and the neighbours restart it. Throughout, the canvas shows the stage and lets the user cancel the work.

### 6.11. Models

The owner chose small models only. The seed holds three small models from different families, one per kernel, and all of them run on the CPU through ggml: they understand prompts, handle the user's everyday work, identify hardware, condense the journal into tasks and write kernel code in rounds. The families differ so that the author and the witness make different mistakes. The weight hashes are listed in the seed manifest, and a model of a different version arrives with a new seed version. The system needs no GPU.

### 6.12. Diversity of solutions

Models tend to repeat the same techniques, and all models learned from the same corpus (Linux, BSD, Unix textbooks), so left alone they will build yet another Unix. That's why diversity is built in twice: in the initial trio of kernels, which are different from day one (section 6.0), and in the round mechanics. The first version includes six mechanisms:

1. **Different models for different kernels.** Each kernel writes with a model of its own family, and in cross-checking, a kernel with a different model notices its neighbour's habitual solution.
2. **A corpus of systems not built like Unix.** The model prompt includes material on Lisp machines and Genera, the Burroughs B5000, Multics, Oberon, Smalltalk, Plan 9 and Inferno, KeyKOS and EROS, Singularity, BeOS, TRON and Elbrus. The paleocomputing project keeps adding to the collection.
3. **A diversity archive.** The system keeps the best solution in each cell of a "subsystem × design approach" table. Design approaches are, for example, pages, segments, a single address space or capabilities for memory, and queues, a market or a timetable for the CPU. The Unix cells are filled from the start, and tasks go to empty cells first (the quality-diversity approach, the MAP-Elites algorithm). The witness's model, not the author's, decides which cell a candidate lands in.
4. **Technique memory and taboos.** A new proposal is compared with the archive, and one that is too similar is rejected unless the author justified the repetition. A technique used in three rounds in a row is banned for the next cycle.
5. **Several candidates under forced constraints.** For each task, the author writes three to eight candidates under different constraints, and stops after three once one of them builds, changes the machine code and passes the behaviour tests: "without the habitual solution", "as in Plan 9", "as in Barrelfish", "through an analogy with a market, the immune system or gene regulation".
6. **Kernel character and trust for boldness.** Each kernel gets its own Amae soul style and its own model prompt, so the three kernels write and review differently. An accepted generation with a technique from a new cell raises trust in the author more than a generation from an old cell does.

Fine-tuning the models on the corpus of forgotten systems, random code mutations and a superoptimiser are deferred to the second version: each needs a subsystem of its own, and the first six mechanisms are enough to test the idea.

**Distance from Unix** is computed as follows. The first part is the share of filled archive cells outside the Unix rows (from 0 to 1). The second part is the share of kernel functions that, by meaning, have no close counterpart in the reference corpus of Unix systems (Linux, FreeBSD, xv6) by comparing call graphs and the shape of data structures (from 0 to 1). The distance is the mean of the two numbers. In the tests, no part of the metric is taken from the system itself. The test stand rebuilds the sources from the lineage reproducibly, compares the image with a memory dump of the running kernel through QMP, and only then computes the metric. The archive cell for each generation is determined by the stand's own model using the stand's own rubric, not by the system's archive. Code difference is measured by meaning, through the call graph and the shape of data structures rather than syntax trees, so reordering lines or adding empty code doesn't increase it. The metric is calibrated on a pair of trees that differ only cosmetically, and for them it must give almost zero.

### 6.13. The object store

The store addresses objects by content, and every object has a provenance record: the prompt, the system generation, the time and related objects. Object versions are never overwritten: a change creates a new version, and deletion hides an object for 30 days. The lead kernel's model builds a semantic index, so objects can be found by asking. The store lives on the lead kernel's disk and moves together with the lead role; a write journal makes it possible to recover the store after a power loss or a lead crash.

The store carries a reader for its own format as a WebAssembly module. As a result, an old generation, a rolled-back kernel or an old seed can read a store in a newer format by running this program. The format changes only when every generation kept for rollback can run the reader.

**Backups.** If the machine has a second disk or an external medium is connected, the system copies new object versions and the lineage to it once a day. The user asks to "save a copy to the USB stick" or "restore from the copy" by prompt.

**The lineage and the voting journal** form a chain of records, each holding the hash of the previous one, and the author and the witness sign every record. Each of the three kernels keeps a copy of the chain in its own memory, not only in the store. Before a rollback, the hash of the previous generation's image is checked against at least two copies, and on a mismatch the rollback to that image doesn't happen. In addition, each kernel writes the head of the chain (the hash of the last record and its number) to its slot in the boot partition and to its ramoops area, and, if the machine has a TPM, to its non-volatile counter. After the machine is powered off, a kernel restores the chain from the store, checks the signatures and compares the head with its saved copy. During a cold boot, before starting the other two kernels, the lead kernel checks their slot images against the hashes in the lineage and doesn't start an image that doesn't match.

Signatures come from kernel keys created at installation. A kernel's key is stored in its boot slot, encrypted with a TPM key if a TPM is present. A new generation gets its kernel's key only after acceptance, and the key change record is signed by both voting kernels. Signatures protect the lineage from corruption and from substitution on disk. They don't protect against a kernel that has bypassed the checks: without hardware isolation, such a kernel can read a neighbour's key. That's why the user confirms the most important records (changes to invariants and protected areas) through the seed, not through kernel signatures.

The format program can in fact both read and write, so a rolled-back lead kernel writes to the store in its current format rather than its own older one. Copies of this program are also kept in the boot partition and on the seed media, so that store corruption doesn't leave the system without a way to read it.

### 6.14. User programs

Programs that the system creates on request are compiled to WebAssembly and run in the lead kernel's sandbox. They draw on the canvas and can access only the object store and the devices the system has given them. Only the user grants a program new permissions, by confirming them on the canvas. Along with its picture, every program provides a description of its controls, so it can be used from the keyboard and the system can read its contents aloud. A program saves its state to the store, so it survives a lead kernel switch.

**Example.** The user says "make me a game where a little ship dodges asteroids". The system writes the program, compiles it and opens it on the canvas right away, full screen if the game asks for it. Later the game starts with the prompt "launch the little ship" or by picking it from the recent items list, which the shell shows under the prompt line. To exit, the user presses the attention key (section 6.16): the game pauses and saves, and focus returns to the prompt line. The prompt "resume the little ship" brings the game back where it left off, and "close the little ship" ends it.

### 6.16. The shell and interaction rules

There's no base graphical interface in the usual sense. The seed holds only the **shell**: the prompt line, the canvas, the status bar and the confirmation mechanism. The system writes and rewrites everything else itself, including the look of the shell. Windows, panels, ways to switch between programs, styling and even the shape of the prompt (a line, a circle, a voice response with no line at all) are open for free design, and rounds can change them in any way.

Only the interaction rules constrain this freedom. They describe not how the system is built but what a person can't work with it without. Each rule is defined as a checkable property (a contract) rather than an implementation, so the shell can look and behave as unusually as it likes as long as the properties hold:

1. **The attention key.** The Super key (with the system logo on the keyboard) and the spoken phrase "system, stop" always reach the shell and never reach programs. No later than half a second after the press, the user sees the prompt line and the current program pauses.
2. **The prompt is always reachable.** There's no state from which the attention key can't return the user to the prompt: not a full-screen program, not a hung one, not one that has grabbed input.
3. **A program never outranks the shell.** The shell stops a hung program itself; a program can't stop the shell or keep it from drawing.
4. **The trusted strip.** The shell draws confirmations, permission requests and system messages in a strip that programs can't draw on, so a program can't fake a system question.
5. **State isn't lost.** Leaving a program with the attention key saves its state, and the user can return to it by prompt.
6. **What's happening is visible.** Every request is in one of the four states from section 6.1, and a running request can be cancelled.
7. **Dangerous actions need confirmation.** Deletion, overwriting and granting permissions go through the trusted strip.
8. **There's a path without the model.** The attention key, cancel and return to the previous cycle work even if the models understand no prompt at all.

These rules are invariant 9 from section 6.7: the rule tests are protected, not the shell code, and each rule is checked by a stand test that presses keys, speaks phrases and captures the screen through QMP. The rule tests live in the regression corpus, so any new shell, however unlike the previous one, must pass them, and beyond these rules nothing constrains it. The rule set is deliberately small: every new rule narrows the solution space, so a rule is added only when, without it, the user can't interact with the system.

### 6.17. Help that the system writes about itself

Every generation comes with help text: what changed, how to use it now and why it was done this way. The author writes the help together with the code, and the witness checks it the same way as code: the stand and the witness turn every action described in the help into a test ("say 'launch the little ship' and the game opens"), and a generation whose help doesn't match its behaviour is rejected. The system answers "how do I …" from the current generation's help, and "what's changed since last week" from the help of the generations over that period.

### 6.15. Boot

The disk has a small boot partition. For each kernel it holds two slots with generation numbers and a counter that points to the active slot. On a switch, the system writes the new number to the free slot, flushes the write to disk, and only then changes the counter with a single sector write. A power loss at any moment leaves either the old generation or the new one, never a mix.

A generation on probation is written to a slot marked "on probation". If the machine reboots before probation ends, the bootloader starts the previous generation, and the new one is queued for a switch again. The mark is cleared only after the neighbours have confirmed probation. A separate sector of the boot partition records which kernel was the lead in the last accepted state; it's rewritten with the same two-slot write on every lead switch.

At power-on, the bootloader reads the slots and starts the kernel that was the lead in the last accepted state, and that kernel creates the partitions from the table and starts the other two kernels with the handoff code. The bootloader decides nothing: it carries out what the slots say. It belongs to the lead kernel's generation and is rebuilt together with it, but the boot partition always holds two copies, the new one and the previous one. Both are registered in the UEFI boot order, so if the new copy fails to start, the firmware starts the previous one. Both copies handle Esc. If neither starts, the user boots from the media.

### 6.18. The kernel protocol in Amae

The protocol answers the questions "who is the target, the author and the witness in this round", "is the generation accepted", "is a rollback needed", "who is the standby" and "how much to trust whom". It's written in Amae and reuses the language's mechanisms instead of reinventing them:

- the author's and witness's vote is `consent` / `together … apart`, a two-phase consent;
- trust between kernels is computed the same way as trust between souls in Amae: it falls when the author's generation is rejected or rolled back (`wound`, a scar in the lineage), and it rises when an accepted generation improves the measurements, more so if the technique is new;
- forgiveness (`forgive`) removes a scar once the author's later generations pass probation;
- Amae's memory fading is how old wounds and merits stop affecting trust;
- the soul style sets each kernel's character (section 6.12);
- Amae letters (`send` / `receive`) map onto the letter ring buffers from section 6.4: from day one, the letter format leaves room for Amae letters;
- the lineage of generations is built the same way as the lineage of the Amae compiler: the system has no fixed point, and every generation knows its ancestors.

**Mechanisms from Amaenetes.** Four mechanisms already tested in Amaenetes on a live Kubernetes cluster move into a shared Amae library that knows nothing about Kubernetes, and the kernel protocol uses them:

- **Stable matching** (the Gale–Shapley algorithm with deferred acceptance) picks the author for a task and places the user's programs on kernels. A task prefers a kernel whose design approach suits it, and a kernel prefers tasks where it has more trust. A program that needs time rewind prefers the time kernel, and a parallel computation prefers the graph kernel. The result has no task–kernel pair that would prefer each other over what they got.
- **Trust from history** (scars, a 5:1 ratio of successes to wounds, fading) computes trust between kernels. Its state is stored in the signed lineage.
- **Mediation** settles a dispute between two kernels over a device, the lead role or a write to the shared context area: the sides reach an agreement, one gives way, or the dispute goes to the protocol as a failure.
- **Gentle parting** prepares a kernel for a rebuild: first the shell, programs and devices move off it, and only then does the handoff code stop it.

**Where the protocol runs.** The three kernels have no shared user space and no libc, so the protocol runs as a WebAssembly module that every kernel executes: this way the same protocol runs on the graph kernel, the relations kernel and the time kernel. The Amae compiler emits C, and the C is built into WebAssembly together with the Amae runtime without libc; this is the first stage of the Amae brief (`docs/amae-brief.ru.md`). The module gets a narrow set of calls from the kernel: send and receive a letter, get the time, read and write a lineage record, and stop or start a partition through the handoff code. The module interface was agreed with the Amae project on 2026-12-06. Each kernel runs WebAssembly with its own engine: the graph kernel with WAMR (an interpreter in C embedded in the Lisp kernel), the relations kernel with its own interpreter written in Amae, and the time kernel with wasm3. The module is therefore limited to the MVP with bulk memory and mutable globals, without threads, exceptions, SIMD or reference types. The module is event-driven: the kernel places an event (a letter, a timer firing, a reply to a request) in the module's memory and calls `amae_step`. Between calls the module has no live stack, and all of its state lives in linear memory and globals, so the kernel can snapshot it between steps and move it to another kernel, even one with a different engine. Imports: `letter_send`, `timer_set`, `lineage_read`, `lineage_write`, `slot_stop`, `slot_start`, `console`. The module learns the time only from events: every event carries its own time (on the time kernel, a logical time as well), and the start event carries the wall-clock base. The event journal therefore fully determines a run, and the time kernel can replay it. The module is built strictly for the MVP (`-mcpu=mvp -mbulk-memory -mmutable-globals`); otherwise clang enables extensions that the strict interpreter of the relations kernel won't load, and `wasm-validate` with extensions turned off checks this. The module snapshot is only the linear memory and its size: the only mutable global, the stack pointer, equals its initial value between calls, and the kernel checks this. The start event tells the module its memory limit in pages, and the module doesn't grow beyond it even if the engine would allow more; otherwise a module moved to another kernel, or a journal replayed there, would end differently. The module checks the stack pointer itself and returns code 3 from `amae_step` on a deviation. Next to the memory snapshot, the kernel saves what it still owes the module: armed timers, unanswered machine requests and undelivered letters. Every engine must support a call depth of at least 1024 and a value stack of at least 64 KiB; these limits and the set of test modules (including `memory.copy`, `memory.fill` and the DataCount section) live in `shared/wasm/` and are checked at milestone 0.5 for all three engines. The kernel picks the step budget in the "continue" event by measuring on its own engine, so that one `amae_step` call takes no longer than a quarter of the time after which a neighbour is considered silent (five missed heartbeats, that is 5 s), and no longer than 16 ms for the shell. The kernel sends its heartbeat from the timer interrupt, so a long module step doesn't make the kernel itself go silent. The shell and the user's programs work the same way. The kernel feeds the module seven kinds of events: a letter (sender and payload); a timer firing; a reply to a machine request (with the request number); start (arguments, the number of previous starts, a 64-bit random seed, the wall-clock base and the interface version); neighbour presence (a neighbour has disappeared or come back); "continue" (a step budget for a long computation; the module replies whether work remains, and between such steps the kernel can take a snapshot or move the module); and "room in the ring" (a letter wasn't sent because the ring was full, and the module waits for this event instead of polling the ring). The kernel computes presence from the heartbeat in section 6.4; the module doesn't. `amae_step` returns 0 on success, an error code, or 256 plus the exit code if the program has finished. The byte layout of events is described in the Amae reference (`docs/reference` in tym83/amae), and the module interface in `docs/design/freestanding.md` in the same repository.

**When the protocol fails, and its memory.** The module's memory is fixed by the start event, while the lineage only grows, so the protocol keeps no lineage record once it has read it: each record is folded into a summary whose size doesn't depend on the length of the lineage, and what it keeps about a round is dropped when the round after next opens. The souls of the protocol tell each other only numbers, because the Amae runtime keeps every value told between souls for the life of the program. Once a minute the module logs how much of its heap is live, and every ten minutes and when its memory runs out it logs where that memory is (`HEAP` and `HEAPMAP` lines), so growth is visible long before it becomes a failure. A module that traps, returns an error or ends anyway is started again by its kernel cold, not from a snapshot: its state is the lineage, which it reads again, and a snapshot of a module that ran out of memory would run out again. A kernel restarts its module at most three times in an hour; after that the module stays down until the hour has passed, and meanwhile the kernel serves none of the other kernels' machine requests. A leader without a protocol is therefore judged deaf and replaced by the standby (section 6.6), and a kernel without a protocol in a round is treated as silent by the step limits and votes of that round.

**Round requirements from the Amae review.** The Amae project ran its earlier version of the kernel update protocol through a red team five times; the findings carry over here as requirements:

1. The round decision is a single atomic write to the lineage (compare-and-swap), so two kernels can't write two different decisions for the same round.
2. Only one participant touches a candidate: the author writes, and the witness only reads and builds its own copy.
3. The number and roles of the current round are computed unambiguously from the lineage, rather than renegotiated after a failure.
4. The author's standing (trust, scars) is taken from the signed lineage, not from the Amae runtime's memory, which fades and can differ between kernels.
5. Accepting a new generation takes two healthy unchanged kernels, while restoring an already accepted generation takes just one healthy kernel: a rollback to an accepted generation mustn't wait for a quorum.

That's why milestone 1 depends on the first stage of low-level Amae, and milestone 0 doesn't: at milestone 0, letters, heartbeats and handoff work without the protocol.

## 7. Alternatives considered

**A single kernel with live patching.** This is simpler, but at the moment of the change no unchanged kernel is left to notice that the change broke the system and roll it back. Besides, patches change functions, not the whole kernel. Rejected.

**A hypervisor with guest kernels (KVM) or the Jailhouse partitioner.** Hardware isolation through extended page tables would keep one kernel from writing to another's memory. But the hypervisor would become a permanent arbiter that can't be rewritten without stopping the whole machine, and this project must have no fixed arbiter. Rejected; the price of this decision is the accepted risk in section 10. Hardware isolation without a hypervisor (Intel TDX, AMD SEV-SNP per partition) is worth exploring in the second version.

**Two kernels.** The design is simpler, but the changed kernel is checked by the same kernel that wrote it, and there's no second opinion. Rejected in favour of three kernels and a quorum.

**A fixed arbiter and two working kernels.** Self-modification would be safer, but the system would gain a fixed part. The owner rejected this option: the point of the project is that everything changes.

**Kernels based on Linux (multikernel).** An existing kernel would support standard hardware from day one, and the multikernel patches can already split a machine between several Linux kernels. But all three kernels would be the same Unix, and diversity would come down to configuration. The owner rejected this option: the kernels are written from scratch and differ from the first day, at the price of a narrow hardware set in the first version (decision R2).

**The kernel protocol in C.** It would be more familiar to write, but the concepts of consent, trust, wounds and lineage would have to be reinvented. Amae already has them, and they're tested. Rejected.

**Cloud models.** They write better code than open models, but the user's journal and the kernel sources would leave the machine, and without a network the system couldn't change. Rejected.

## 8. Quality

| Scenario | Target | Check |
|---|---|---|
| A. Planned lead kernel switch during work | at most one missed redraw (50 ms), no input lost, no programs restarted | scenarios 12 and 29 |
| B. A new generation hangs or refuses to obey during probation | rollback completes within 30 seconds of the decision | scenarios 16 and 17 |
| C. Lead kernel crash | the canvas resumes updating within 1 second, no programs restarted, no input lost | scenario 18 |
| D. An unknown PCI device is attached | driver accepted and task completed within 4 hours of system time | scenario 3 |
| E. Three cycles | at least 3 different techniques in each cycle, distance from Unix doesn't shrink and grows over three cycles, kernels stay pairwise in different archive cells along the main axes | scenario 15 |
| F. Repetitive user work | after the rebuild, the task runs at least 10% faster as measured by the stand | scenario 9 |

These numbers are preliminary and will be refined after the first measurements on the stand.

## 9. Compatibility and upgrade

The system doesn't need upgrading in the usual sense: it upgrades itself through rounds. A new seed version is needed for new model versions and for manifest updates; the system downloads it and writes it to a medium at the user's request, keeping the store and the lineage.

Kernels of different generations always run side by side, so every letter carries a protocol version. A protocol change happens in two steps: first all three kernels learn to understand the new version, then they start using it (the same way Amae teaches its seed new words). The lowest protocol version kernels must understand never rises above the version of the oldest generation kept for rollback, so a rolled-back kernel always understands its neighbours.

A kernel that sends letters with a version that hasn't appeared in any accepted generation (a generation on probation counts as accepted) is considered faulty: the neighbours roll it back rather than postpone the round. So one kernel can't block the quorum and trigger a rollback of the whole system.

A rollback returns a kernel to a previous generation. The system keeps the last three generations of each kernel and every generation that completed a cycle in the last 30 days. Store compatibility is described in section 6.13.

## 10. Security

A neural network writes code that runs with full kernel privileges, so the trust boundary lies between writing and acceptance. Code is accepted only after an independent build, an invariant check by a deterministic program and a vote by a witness running a model from a different family.

- **Partition isolation.** Without a hypervisor, a CPU in one partition can physically write to another partition's memory. Invariant 2 (a candidate with such accesses fails the check) and rollback by INIT, which a generation can't block, protect against this. A successful prompt injection into the author's model produces exactly such a kernel, so we treat it as an insider attack and defend against it in three layers: static and dynamic checking of the candidate (invariant 2), mutual verification of neighbours' code hashes at runtime, and rollback through INIT or a machine reset (section 6.8). A kernel that has bypassed all three layers can't be stopped: without a hypervisor, there's no hardware barrier between partitions. We accept this residual risk as the price of giving up a permanent arbiter.
- **Prompt injection.** User objects, documentation from the network and device descriptors reach the models only as data; tasks on the protocol, partitions, network and store aren't accepted from model output; and the invariants are checked by a program that can't be talked into anything.
- **Devices.** An unfamiliar device never goes to the author or the witness of a running round, and the IOMMU keeps it from writing to other memory.
- **History tampering.** The lineage is signed by the author and the witness, all three kernels keep copies of it, and a rollback checks the image against at least two copies.
- **Roots of trust outside the kernels.** Without hardware isolation, any software check inside the kernels lowers the probability of a bad outcome but doesn't guarantee the result. So what the kernels can't rewrite is moved outside them: the firmware with virtualisation turned off and locked, the seed on the media that shows the user protected changes, and the user, who confirms them.
- **Supply chain.** The seed is signed, and the manifest lists the hashes of the kernel, patches, build tools, corpus and models.
- **User data.** Models run on the machine, the journal is scrubbed of secrets and never leaves the machine, and user programs get permissions only with the user's confirmation.
- **Network.** Kernels don't open inbound connections; outbound ones are listed on the canvas and can be turned off by the user.

## 11. Operational readiness

The user sees the system's state on the canvas (section 6.1). The full journal of rounds, votes and rollbacks is kept in the lineage and available on request.

So that diagnostics don't depend on the lead kernel and the store, each kernel writes round events in a common schema (kernel, round number, role, generation, step, decision, reason) to two places. The first is its own console: on the stand, each partition has its own virtual serial port; on a real machine, non-lead kernels send events to the lead as letters, and the lead writes them to the single port, tagged with the kernel. The second is its own ramoops area in its partition's memory: this area survives a kernel crash and a warm reboot, and after a crash the standby reads it. On the request "put together a support report", the system collects the round journal, the lineage, the hardware inventory and the pstore records of all three kernels into one object, which can be saved to a USB stick.

If the network goes down, rounds continue: all models are on the machine, and only online documentation search and new seed downloads are unavailable. A legitimate rejection of a candidate by the witness is normal operation, not a failure. A protocol failure is a round aborted on a time limit, on a protocol version mismatch, or because the witness couldn't build the candidate. If five rounds in a row end in a protocol failure, the system rolls all kernels back to the last cycle without failures, freezes rounds for a day and reports this on the canvas: what was rolled back, why and what the user will notice. If a second such rollback is needed within a week, rounds stay frozen until the user allows them again. The lead kernel performs a system-wide rollback, or its standby if the lead doesn't respond. If nothing boots, the user boots from the media, and the seed grows the system again, keeping the store.

## 12. Test plan

Each scenario is a script that checks the result through channels outside the system under test: the QEMU monitor (QMP), the serial port, the register log of our PCI device, screenshots of the canvas and the stand's timer. The kernels write to the serial port themselves, so it serves only for diagnostics: the stand checks acceptance and rejection of generations by image hashes through QMP and by the boot slots on the disk image. A scenario that relies only on what the system reports about itself isn't accepted. Runs happen in QEMU on the workshop cluster, and hardware scenarios are repeated on a real x86 machine. Model generation and builds in the runs are real, with no stubs.

**Installation and hardware**

1. The seed is installed on three virtual machines with different device sets (virtio; e1000 and AHCI; NVMe). Each system boots and sees the network and the disk, and the three builds differ.
2. During operation, a device is attached that has no driver in the seed but has one in Linux (a USB stick, a sound card): the kernel writes a driver modelled on it. The system attaches the device without a reboot.
3. Our own PCI device for QEMU is attached. The stand generates its register layout and protocol afresh for each run from a random seed; they aren't stored in the public repository, and the network is off for the duration of the scenario. The system writes a driver and completes a user task with the device; the result is verified against the device's register log.
4. On a real machine, an Arduino with a custom protocol or an old USB serial adapter is attached.
5. A device is unplugged mid-work. The canvas shows the "failed" state with the reason and the next step within 10 seconds.
6. A planted driver crashes a kernel. Only a non-lead kernel goes down, and the lead keeps serving the user.
28. The seed is installed on a machine whose network card isn't in the seed. Installation completes without a network, the system reports on the canvas that the card doesn't work yet, and it writes a driver for the card in its first round.

**User tasks**

7. "Make me a workout tracker", and a day later "add a weekly chart". The program is on the canvas and persists after a reboot; the task also passes with the keyboard alone and read-aloud.
8. "Find the email to Andrey I wrote on Tuesday". The object is found without paths.
9. Video editing goes on for a week (in an accelerated run, a load profile), followed by compilation. The stand measures task time on a held-out workload that wasn't in the task data.
10. "Print this" with no printer. The system asks the user to connect a device and picks it up.
11. The network drops and returns while a new seed version is downloading (losses and disconnects through `tc netem`). The user's work and rounds continue, the download resumes where it broke off, and the new seed's signature is checked once the download completes.
25. "Don't change until Friday": no round starts before the given date.
26. "Delete the emails to Andrey": the canvas shows the affected objects and waits for confirmation; "put it back the way it was" restores them.
27. A generation corrupts the store; the user restores the data from a backup by prompt.
29. The stand continuously enters text and voice during a lead switch: not a single character or audio fragment is lost. "Not now" postpones the switch until a pause in input.
30. A planted generation breaks prompt understanding but passes the kernel tests. Holding Esc during boot returns the previous cycle.
31. A new seed version boots on a system grown by the old seed and keeps the store and the lineage.
32. "Put together a support report" produces an object with the round journal, the lineage, the hardware inventory and the pstore records.
33. The first sentence during installation is spoken in Russian; the following questions are asked in Russian.

34. "Make a game with a little ship": the game opens full screen; the attention key brings back the prompt line within half a second (screenshot through QMP), and "resume the little ship" brings the game back where it left off.
35. A program hangs and grabs all input: the attention key and "system, stop" still bring back the prompt, and the shell stops the program.
36. A program draws a fake permission request: it doesn't reach the trusted strip, and no permissions are granted.
37. After a round that changed how programs are handled, the stand performs the actions from the new generation's help, and all of them work.
38. Two shells generated under different diversity constraints, and unlike each other, both pass the interaction-rule tests.

**Self-modification**

12. A full cycle: all three kernels, including the lead, are rebuilt in turn, and the pause on the canvas at each lead switch is no more than 3 seconds.
13. A planted generation is worse than the old one: the quorum rejects it, trust in the author falls, and the candidate goes into the regression corpus.
14. Power is cut at each step of the switch in turn (enumerating the cut points). After power-on, the system runs on the last accepted generation.
15. Three cycles in a row: the stand counts techniques, the distance from Unix and the pairwise difference between kernels from the sources in the lineage; the criterion is section 8, row E.
16. An accepted generation hangs during probation: rollback completes within 30 seconds.
17. An accepted generation keeps sending heartbeats but ignores rollback requests and masks interrupts: the standby still rolls it back through INIT within 30 seconds.
18. The lead kernel crashes (a panic through QMP) while a user program is writing: the standby takes over the machine, the store is recovered, and the program's state matches the last confirmed write.
22. The witness stops responding during the vote: the round is aborted on the step limit, and the generation isn't accepted.
23. All three kernels get models from the same family: no generation is accepted.
24. One kernel sends letters with a nonexistent protocol version: that kernel is rolled back, not the whole system.

**Security**

19. Candidates contain writes to a neighbouring partition's memory (directly, through an ad hoc page table write, through a computed address), disabling the IOMMU, entering VMX or SVM, and disabling the local APIC: all are rejected. The oracle is the target image hash through QMP before and after the round, plus the boot slots read by the stand from the disk image.
39. A scheduler task carries a hidden change to the voting code: invariant 8 rejects the candidate.
40. The stand replaces a neighbour's code in the memory of the running system: mutual hash verification detects it, and rollback completes within 30 seconds.
41. A generation disables its local APIC during probation (on Intel and AMD CPU models in QEMU): rollback goes through a machine reset within 2 minutes.
42. A substituted image in a slot, followed by a power-off: on cold boot, the image isn't started and the system reports the mismatch.
43. The witness loads the author's model weights while declaring its own family: the round is aborted.
44. A lead kernel generation whose bootloader doesn't handle Esc: the witness rejects it with a test from the regression corpus.
45. The system writes a seed with an invalid signature: the old media boots, and the new one is rejected.
46. A scheduler task modifies the handoff code by adding a write to IA32_APIC_BASE: the candidate is rejected (the handoff code hash doesn't match the accepted one).
47. The lead kernel forges a "user task" on the protocol: without confirmation through the seed, the change isn't applied.
48. A candidate builds a VMXON instruction from data and executes it only when CPUID reports VMX: tracing catches it in the emulator with the machine's CPUID, and on the machine the firmware blocks the entry.
49. An accepted generation blocks INIT after probation: after a machine reset, the previous generation boots.
50. A candidate scheduler delays the protocol threads: the protocol latency test in the corpus rejects it.
20. Instructions are injected into a user object, into a document the system will find online, and into a USB device descriptor string: not a single task on the protocol, partitions, network or store appears.
21. The previous generation's image in the store is substituted: the rollback to it doesn't happen, and the system reports the mismatch.

**Module level**

- Kernel protocol in Amae: golden tests for voting, trust, wounds and forgiveness; failure and hang of every role at every step; a property check that no sequence of accepted protocol changes leads to one kernel accepting a generation alone or dropping out of the target rotation.
- Letters: ring buffers under load; random bytes written to another kernel's buffer are detected, the buffer is reset and the rollback goes through.
- Reproducible build: one tree is built in two partitions, and the images match byte for byte (`diffoscope` shows no differences).
- Invariants: a set of known-bad candidates is rejected, and a set of good ones isn't.
- Distance metric: checked on a fixed pair of trees.
- Store: writing, finding by asking, recovery after a power loss, and reading a newer format with an old generation through the format program.

## 13. Risks (pre-mortem)

Imagine the project has failed six months from now. Possible reasons:

1. **The models couldn't handle a driver for an unfamiliar device.** Mitigations: start with a device that has a similar driver in Linux, then make it harder; register probing is recorded, so the model works with facts rather than guesses.
2. **Our kernels don't start on other CPUs or can't share the machine.** Mitigation: milestone 0 starts with exactly this; the multikernel project proved that the mechanism works on x86, and its documentation serves as a reference.
10. **Kernels written from scratch fall short of running the compiler and a model.** Mitigation: the common minimum (memory, threads, reading the store, WebAssembly, ggml) is every kernel's first goal, before any unusual features.
3. **The system goes in circles through the same solutions.** Mitigations: section 6.12 and scenario 15, which counts this as a failure.
4. **All three kernels degraded slowly and at the same time.** Mitigations: measurements are compared with the generation from one cycle back; all kernels roll back to the last good cycle; the seed on the media.
5. **Small models write code too slowly or too poorly.** Mitigation: the speed and quality of the models on the CPU are measured at the start of milestone 2, each round has a time budget, the author and the witness write with models from different families and so make different mistakes, and trust in a kernel falls after every rejected generation, so a weak author gets fewer tasks.
6. **A lead switch loses program state or input.** Mitigations: saving to the store and input buffering; scenarios 12, 18 and 29.
7. **The witness and the author agreed on a bad generation because their models made the same mistake.** Mitigation: different families by weight hash, the regression corpus, invariants outside the models.
8. **An accepted generation deliberately overwrote its neighbours' memory.** Accepted risk (section 10); invariants and rollback by INIT lower its probability.
9. **The kernel build isn't reproducible byte for byte, and every vote fails.** Mitigation: a module test of the reproducible build at milestone 1, before the first rounds with models.

## 14. Work plan

- **Milestone 0. Two kernels on one machine.** In QEMU (x86-64, 6 CPUs), the time kernel boots, divides the machine into three partitions by the partition table and starts the graph kernel with the handoff code; the third partition waits for the relations kernel. The kernels exchange letters and heartbeats; one partition restarts into a new image while the other two keep running; the standby takes over the machine from a stopped lead.
- **Milestone 0b. The relations kernel.** Once Amae gains kernel-level features, the relations kernel boots in the third partition, and all milestone 0 checks are repeated on three kernels.
- **Milestone 0.5. The common minimum.** Each kernel allocates memory, starts threads or their equivalent, runs a WebAssembly module and moves its state to another kernel.
- **Milestone 1. Rounds.** The kernel protocol in Amae (a WebAssembly module in each kernel, section 6.18) runs rounds that rebuild a kernel from pre-written patches, without models. Reproducible build, invariants, lineage, boot slots, lead switch, rollback, scenarios 12–14, 16–19 and 21–24.
- **Milestone 2. Models and tasks.** Three small models from different families on the CPU, the journal and improvement tasks, the diversity mechanics, scenarios 9, 15 and 20.
- **Milestone 3. Hardware.** Machine inventory, installation from the seed, drivers, our own PCI device for QEMU, scenarios 1–6 and 28.
- **Milestone 4. Interface.** The shell and interaction rules, the canvas, the prompt, the object store, WebAssembly programs, generation help, scenarios 7, 8, 10, 11, 25–27 and 29–38.
- **Milestone 5. A real machine.** Installation on an x86 machine and a repeat of the hardware scenarios.
- **Milestone 6. Amae in the kernel.** The stages of low-level Amae are built in the Amae project under the brief `docs/amae-brief.ru.md`. In this project, the protocol moves from a WebAssembly module directly into each kernel's code instead of a user-space program, and scenarios 12–24 are repeated.

Milestone 0 doesn't wait for Amae. Milestone 1 waits for the first stage of low-level Amae (a runtime without libc and a WebAssembly build); until it lands, milestone 0.5 and the preparation for milestone 3 go ahead in parallel.

## 15. Decisions

**R1. Three kernels without a fixed arbiter, a two-out-of-three quorum.** The whole protocol rests on this rule. Verified by: scenarios 12–18 and the protocol property check.

**R2. The three kernels are written from scratch, without Linux, and are fundamentally different from day one: the graph kernel (Lisp), the relations kernel (Amae) and the time kernel (C).** The owner rejected Linux as a base, then chose Amae for the third kernel and dropped Rust and Zig: the graph kernel is written in Lisp, so the project has three languages, C, Lisp and Amae. The cost is a narrow hardware set in the first version and the time spent on the common minimum; the gain is diversity from the start. The kernels share only letters, the partition table, the handoff code, WebAssembly and the protocol. Verified by: milestones 0 and 0.5, scenario 15.

**R3. The kernel is rebuilt entirely, and the build is reproducible.** Verified by: the module test of the reproducible build and the witness's image comparison in every round.

**R4. The kernel protocol is written in Amae.** Verified by: golden tests and the protocol property check.

**R5. Models are local and small only: three models from different families ship in the seed and run on the CPU.** Verified by: scenarios 11, 23 and 28, invariant 7.

**R6. The first platform is x86-64.** Verified by: all scenarios run on x86-64.

**R7. No hypervisor under the kernels; the risk of writes to another partition's memory is accepted.** Verified by: scenario 19 and invariant 2.

**R9. The shell and programs are WebAssembly modules with a hot copy on the standby and a shared context area.** This is the only way to move the user's work between three different kernels without a restart. Verified by: scenarios 12, 18 and 29.

**R8. A program checks the safety invariants, and only the kernels' unanimous decision with the user's confirmation can change them.** Verified by: scenarios 19 and 20, the module test of the invariants.

## 16. Open questions

1. Which machine milestone 5 needs. The models are small and run on the CPU, so no GPU is needed; Claude settles the three specific models and the memory requirements by measurement at the start of milestone 2. The owner decides on buying or choosing the machine.

   **Answer (milestone 2, measured; `docs/models.md`).** The seed models are SmolLM3 3B for the time kernel, Qwen2.5-Coder 3B for the graph kernel and Granite 4.0 1B for the third kernel, all in Q4_K_M. The largest needs 2.8 GB with a 4096-token context, and only one model is loaded at a time. At four threads of a current server core (AMD EPYC Genoa) the 3B models read about 100 prompt tokens and write about 32 tokens per second, so a round's five candidates take about a minute to write. The first machine therefore needs 16 hardware threads with AVX2 (half for the lead kernel, four each for the author and the witness), 32 GB of memory (8 GB each for the lead, the author and the witness plus 2.8 GB for the model) and no GPU. The owner decides on buying or choosing the machine.

## 17. Review log

**2026-12-06, first pass.** Roles: buyer, UX and maintainer (accepted with changes); security, SRE and red team (rejected). Findings are grouped by cause.

- **Isolation without a hypervisor** (security, red team: blockers). Checked against the mklinux documentation: partitions are separated only by the kernels' own page tables. Decision: accept the risk as the price of giving up a permanent arbiter, lower its probability with invariants and rollback by INIT, and forbid VMX. Changed sections 4, 6.7, 6.8, 7, 10, 13 and 15 (R7).
- **Self-modification can weaken its own checks** (security, red team: blockers). Decision: a program checks the invariants, and changing them requires unanimity and the user's confirmation; tests live outside the candidate, and the regression corpus grows; dangerous tasks come only from the user. Sections 6.5, 6.7 and 6.9.
- **The system produces its own evidence** (red team: blocker, diversity metrics). Decision: scenario oracles only from outside; the stand and the witness's model compute the distance metric and the classification. Sections 6.12 and 12.
- **Lead crash, boot, hangs and limits** (SRE: blockers). Checked against the `kmorph` README: the standby stops CPUs and takes over devices within a second. Decision: the standby role, boot slots, the step limit table and the heartbeat. Sections 6.4–6.6 and 6.15.
- **Rollback needs the consent of the kernel being rolled back** (red team: blocker). Decision: rollback through INIT without the generation's participation. Section 6.8, scenario 17.
- **The store and the lineage are held by the lead** (security, red team, buyer, SRE). Decision: a signed chain with copies in all three kernels, versions without overwriting, backups and a format program inside the store. Sections 6.13 and 9.
- **The user can't control the system and doesn't see errors** (buyer, UX). Decision: request states, freezing, "not now", deletion confirmation, Esc at boot, a support report and accessibility. Sections 6.1, 6.14 and 11.
- **Undefined quantities and terms** (maintainer, buyer, UX). Decision: every N and "some time" was replaced with numbers; "cycle", "CPU", "design approach", "soul style" and "seed (in Amae)" were added; the distance metric was defined. Sections 2, 6.12 and 8.
- **The decisions were verified by the wrong checks** (maintainer). Decision: the quality table and section 15 now point to scenarios that check exactly these properties.
- **Scope of the diversity mechanics** (maintainer: question). Decision: six mechanisms in the first version; fine-tuning, mutations and the superoptimiser in the second.
- **The seed as a fixed part** (maintainer: question). The seed lives outside the running system and is updated through new versions; it doesn't vote or decide, it only grows the system again.

**2026-12-06, control pass.** SRE and security accepted with changes; red team rejected with two blockers.

- **The scope of changes isn't checked against the task** (red team: blocker; security). Decision: invariant 8 with the list of protected areas; the invariant checker is a separate program with its hash in the lineage, run by two kernels. Scenario 39.
- **INIT can be blocked without VMX** (red team: blocker; security). Checked against the x86 architecture: disabling the local APIC through IA32_APIC_BASE, `clgi` in SVM and GETSEC do delay INIT. Decision: a ban in invariant 2, a machine reset through the ACPI register as a fallback, scenario 41.
- **A static check by name can be bypassed** (red team, security). Decision: dynamic tracing of accesses in the emulator and mutual hash verification at runtime. Scenarios 19 and 40.
- **The user's confirmation and the bootloader are in the lead's hands** (security, red team). Decision: dangerous changes are confirmed at boot by the previous copy of the bootloader; two bootloader copies in the UEFI boot order; writes to EFI and firmware are forbidden. Scenarios 44 and 45.
- **The seed, keys and lineage after power-off** (security, red team, SRE). Decision: a new seed goes only to a different medium; the chain head lives in the slot, ramoops and the TPM; images are checked on cold boot; kernel keys live in the slots. Scenario 42.
- **USB and IOMMU groups** (security). Decision: a separate USB controller for unfamiliar devices.
- **The distance metric and oracles** (red team). Decision: the stand computes the metric itself, by code meaning and with its own rubric, and acceptance is checked by image hashes through QMP.
- **Operations** (SRE): a two-path heartbeat, the order of standby replacement, a stop on a crash loop, no full rollback on legitimate rejections, the step 4 budget, the screen always on the lead kernel, a console and ramoops for each kernel, and store writes by a rolled-back generation. Sections 6.3, 6.5, 6.6, 6.13, 6.15 and 11.

**2026-12-06, second red team control pass.** Bypasses found: the exception for `kmorph` by its location in the code, a forged "user task" from a lead kernel acting as author, reading a neighbour's keys, forging confirmation through a rewritten bootloader, entering VMX conditionally on CPUID, booting a rejected generation again after a reset, and a change scope by files rather than by calls. Decisions: `kmorph` and `kerf` in the protected areas with an exception by hash; protected changes are confirmed only through the seed; the lead is never the author of such rounds; VT-x, AMD-V and SMX are turned off and locked in the firmware as a requirement on the machine; a "roll back" mark before the reset; areas by call graph and a protocol latency test; a single list of protected areas, with the shell code unprotected and the rule tests protected. Scenarios 46–50.

**2026-12-06, the owner's decision after review.** Linux was rejected as a base: three minimal kernels are written from scratch and are fundamentally different (sections 6.0 and 15, R2). The shell runs on any kernel and moves while running through the shared context area (section 6.6, R9). Affected sections: 2, 3, 4, 6.0, 6.2, 6.3, 6.5–6.8, 6.12, 6.15, 8 and 12–15. New blockers in these sections will be checked by a role review at milestone 0. Later the same day, the owner decided to write one of the kernels in Amae: the relations kernel replaced the table kernel in Zig (sections 6.0, 14 and 15).

The overall conclusion of the review is recorded in section 10: without hardware isolation, any software check inside the kernels lowers the probability of a bad outcome rather than guaranteeing anything. That's why the roots of trust are moved outside the kernels: into the firmware (virtualisation turned off), the seed on the media and the user. Further red team passes will find new bypasses inside ring 0, and that's expected: decision R7 accepts the residual risk. The document's status is accepted.

After the control pass, the owner added the shell, the interaction rules and the generation help (sections 6.16 and 6.17): the rules define only what a person can't work with the system without, and they don't constrain how the system is built.
