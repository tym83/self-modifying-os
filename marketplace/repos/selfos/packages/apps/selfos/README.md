# Watching the machine

[Русская версия](README.ru.md)

The application Self-modifying OS runs one whole machine in a pod. QEMU emulates seven processors and 2 GiB of memory, and three kernels share them: `time`, written in C, `graph`, written in a Lisp with a compiler of its own, and `graph-b`, a second copy of `graph` that holds the third place until another kernel is written. They rebuild each other in rounds. The page shows what comes out of the machine at that moment: the lines of its three serial ports, the history that the kernels write to their disk, and the log of the build service. Nothing on it is recorded beforehand.

To install the application, read [INSTALL.md](../../../../../../INSTALL.md).

## What a round is

In a round one kernel is the target. A second kernel, the author, has the target built with a change. The third kernel, the witness, has the same sources built again by its own copy of the compilers, compares the two images and has the result checked. The target is replaced only when both agree. The new generation then goes through a probation, in which it has to beat and to answer; if it fails, the previous generation is started again.

The kernels cannot compile yet. A build service, which runs beside the machine in the same pod, compiles for them, and they reach it through the machine's memory. The changes are patches prepared in the repository. The [protocol](../../../../../../docs/design.md) that chooses the roles and counts the votes is written in the Amae language and runs inside every kernel as a WebAssembly module.

## Runs

| `scenario` | What happens |
|---|---|
| `cycle` | All three kernels are replaced by their second generation |
| `reject` | The first change of `graph` breaks a rule of the system and is rejected. The next two are accepted |
| `crash` | A new `graph` crashes 30 seconds after its start and is taken back |
| `hang` | A new `graph` goes on beating but no longer answers, and is taken back |

The value `scenario` chooses the run after a start. On the page you can start another one, which ends the current run for everybody who watches. Under each console there is a field for commands to that kernel. `halt` stops the kernel, and after a while another one notices and takes over.

The machine is powered off 30 minutes after its last round, because its kernels take from 0.8 to 1.7 processors even when no round is open. The page then keeps the record of the run. Set `idleMinutes` to change that; with `0` the machine stays on.

## Times, processors and memory

These are measurements from machines of GitHub Actions with four processors of different makes, in December 2026. With the default limits the firmware printed its first line 2 to 7 seconds after power-on, and the first kernel, `time`, reported after 7 to 13 seconds. The first round opens after 50 to 70 seconds, because the kernels first have to hear each other. A round took from 41 to 66 seconds, 20 of which are the probation, and the whole run `cycle` ended 4 to 5 minutes after power-on. A higher limit of memory changed little.

| Limits | Runs of `cycle` | Finished as they should | From power-on to the end of the last round |
|---|---|---|---|
| 4 processors, 512 MiB to 2 GiB | 4 | 4 | 3 min 16 s to 4 min 16 s |
| 3 processors, 384 MiB to 2 GiB | 10 | 10 | 3 min 51 s to 4 min 57 s |
| 3 processors, 256 MiB | 1 | 0, the pod ran out of memory | |
| 2.5 processors, 512 MiB | 2 | 1 | 3 min 48 s |
| 2 processors, 512 MiB to 2 GiB | 4 | 3 | 4 min 3 s to 5 min 55 s |
| 1.5 processors, 2 GiB | 1 | 1 | 6 min |
| 1 processor, 2 GiB | 1 | 1 | 6 min 46 s |

The kernels have deadlines in real time. With fewer than three processors a new generation can miss them and is then taken back as if it had failed, although nothing is wrong with it. This is why the default limit is 3 processors. On a slow or busy node, raise it to 4. The files of a run take about 630 MB of the node's disk.

## Values

| Value | Default | Meaning |
|---|---|---|
| `scenario` | `cycle` | The run after a start |
| `idleMinutes` | `30` | Minutes after the last round at which the machine is powered off |
| `resources.cpu` | `3` | Limit of processor time. The pod requests 1 |
| `resources.memory` | `384Mi` | Memory, requested and limited |
| `host` | empty | Host name for the page. Without it there is only a Service |
| `ingressClassName` | empty | Ingress class, when it is not the default one |
| `tlsSecret` | empty | Secret with the certificate for the host. Cozystack gets a certificate itself |

The user is `visitor`. The password is made at the first installation and kept in the Secret `<release>-credentials`, in Cozystack `selfos-<name>-credentials`. Everybody who knows it can start runs and type commands to the kernels.

The disks of the machine are kept only as long as the pod. A replaced pod starts a new run.
