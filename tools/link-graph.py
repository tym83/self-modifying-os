#!/usr/bin/env python3
"""Keep the Lisp compiler's exact text addresses, link the C interpreter after it.

link-graph.py OUT [PART_BASE]: PART_BASE (hex) is 10000000 for graph and
30000000 for the interim graph-b; the image starts at PART_BASE + 0x100000
and the interpreter at PART_BASE + 0x200000."""
import pathlib
import struct
import subprocess
import sys
out = pathlib.Path(sys.argv[1])
part = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0x10000000
source = out.with_suffix('.lisp.elf')
entry = struct.unpack_from('<Q', source.read_bytes(), 24)[0]
code = out.with_suffix('.code.bin')
obj = out.with_suffix('.code.o')
subprocess.run(['objcopy', '--dump-section', f'.text={code}', str(source)], check=True)
subprocess.run(['objcopy', '-I', 'binary', '-O', 'elf64-x86-64', '-B', 'i386:x86-64',
                '--rename-section', '.data=.graph.text,alloc,load,readonly,code,contents', str(code), str(obj)], check=True)
script = out.with_suffix('.ld')
script.write_text(f'''ENTRY(graph_start)
graph_start = {entry};
SECTIONS {{
 . = {part + 0x100000:#x};
 .graph.text : {{ KEEP(*(.graph.text)) }}
 . = ALIGN(4096);
 .handoff : {{ KEEP(*(.handoff)) }}
 ASSERT(. <= {part + 0x200000:#x}, "Lisp image overlaps WAMR")
 . = {part + 0x200000:#x};
 .text : {{ KEEP(*(.native_entry)) *(.text .text.*) }}
 . = ALIGN(4096);
 . = . + RODATA_PAD;
 .rodata : {{ *(.rodata .rodata.*) }}
 . = ALIGN(4096);
 .data : {{ *(.data .data.*) }}
 .bss : {{ *(.bss .bss.*) *(COMMON) }}
 ASSERT(. <= {part + 0x1000000:#x}, "WAMR image overlaps Lisp runtime")
 /DISCARD/ : {{ *(.eh_frame) *(.note .note.*) *(.comment) }}
}}
''')
# Existing external m0 oracles locate Lisp symbols through this map; the
# checker that link-clean.py runs needs it too, so it is written first.
out.with_suffix(out.suffix + '.map').write_bytes(pathlib.Path(str(source) + '.map').read_bytes())
# the models (docs/models.md): ggml and the runner, and gcc's helpers they need
libgcc = subprocess.run(['gcc', '-print-libgcc-file-name'], check=True, capture_output=True, text=True).stdout.strip()
subprocess.run([sys.executable, str(pathlib.Path(__file__).with_name('link-clean.py')), str(out), 'ld', '-nostdlib', '-static', '-z', 'max-page-size=0x1000', '--no-dynamic-linker',
                '--gc-sections', '-u', 'graph_entry', '-T', str(script), '-o', str(out), str(obj),
                'build/graph-handoff.o', 'build/graph-probe.o', '--start-group', 'build/graph-wamr/libwamr.a',
                'build/infer-graph/libinfer.a', libgcc, '--end-group'], check=True)
