# Software of others in the images

The self-modifying OS is under the Apache License 2.0. Its images also hold programs of others, which keep their own licences.

## The image of the machine

It is built from packages of Ubuntu 24.04, taken from the Ubuntu archive as it was on 9 December 2026. The licence of every package is in the image, in `/usr/share/doc/<package>/copyright`. The sources are the source packages of the same day at [snapshot.ubuntu.com](https://snapshot.ubuntu.com). The programs that the machine uses:

| Program | Package | Licence |
|---|---|---|
| QEMU 8.2.2, which emulates the machine | `qemu-system-x86` | GPL 2, parts under other free licences |
| OVMF, the UEFI firmware, from EDK II | `ovmf` | BSD-2-Clause-Patent, parts under other free licences |
| GCC and GNU Binutils, which compile the time kernel | `gcc`, `binutils` | GPL 3, the runtime library with an exception for compiled programs |
| SBCL 2.2.9, which runs the compiler of the graph kernel | `sbcl` | public domain, parts under MIT and BSD licences |
| GNU C Library, GNU Make, CMake, Git, GNU Patch, rsync | `libc6`, `make`, `cmake`, `git`, `patch`, `rsync` | LGPL 2.1, GPL 3, BSD-3-Clause, GPL 2, GPL 3, GPL 3 |
| Python 3.12, which runs the build service and the page | `python3` | PSF License |

These are compiled from their sources, and their licences are in `/opt/selfos/licenses`:

| Program | Where it is | Licence |
|---|---|---|
| [wasm3](https://github.com/wasm3/wasm3) | in the time kernel, and as sources | MIT |
| [WebAssembly Micro Runtime](https://github.com/bytecodealliance/wasm-micro-runtime) 2.2.0 | in the graph kernel, and as sources | Apache 2.0 with the LLVM exception |
| [WABT](https://github.com/WebAssembly/wabt) 1.0.36 | `wat2wasm` and `wasm-validate` | Apache 2.0 |
| [Amae](https://github.com/tym83/amae) | its runtime is in the protocol module | Apache 2.0 |

The build of `selfos.iso` in the repository also needs the Limine boot loader. The image does not hold it: the machine of milestone 1 has a loader of its own.

## The image of the handbook and the lab

| Program | Where it is | Licence |
|---|---|---|
| [Pyodide](https://github.com/pyodide/pyodide) 314.0.8 | runs the project's test host in the browser | MPL 2.0 |
| [CPython](https://github.com/python/cpython) 3.14.2 | in Pyodide | PSF License |
| [Emscripten](https://github.com/emscripten-core/emscripten), [libffi](https://github.com/libffi/libffi), [hiwire](https://github.com/pyodide/hiwire) | in Pyodide | MIT; MIT; MPL 2.0 |
| [nginx](https://nginx.org) on Alpine Linux, the image `nginxinc/nginx-unprivileged` | serves the pages | BSD-2-Clause; its packages have their own |

The licences of Pyodide and what is in it are served with the lab, in `lab/licenses/`. The pages use the fonts of the reader's system; no font is in the images.
