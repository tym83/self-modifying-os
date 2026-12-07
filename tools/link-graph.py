#!/usr/bin/env python3
"""Keep the Lisp compiler's exact text addresses, link the C interpreter after it."""
import pathlib
import struct
import subprocess
import sys
out = pathlib.Path(sys.argv[1])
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
 . = 0x10100000;
 .graph.text : {{ KEEP(*(.graph.text)) }}
 . = ALIGN(4096);
 .handoff : {{ KEEP(*(.handoff)) }}
 ASSERT(. <= 0x10200000, "Lisp image overlaps WAMR")
 . = 0x10200000;
 .text : {{ KEEP(*(.native_entry)) *(.text .text.*) }}
 . = ALIGN(4096);
 .rodata : {{ *(.rodata .rodata.*) }}
 . = ALIGN(4096);
 .data : {{ *(.data .data.*) }}
 .bss : {{ *(.bss .bss.*) *(COMMON) }}
 ASSERT(. <= 0x11000000, "WAMR image overlaps Lisp runtime")
 /DISCARD/ : {{ *(.eh_frame) *(.note .note.*) *(.comment) }}
}}
''')
subprocess.run(['ld', '-nostdlib', '-static', '-z', 'max-page-size=0x1000', '--no-dynamic-linker',
                '--gc-sections', '-u', 'graph_entry', '-T', str(script), '-o', str(out), str(obj),
                'build/graph-handoff.o', 'build/graph-probe.o', 'build/graph-wamr/libwamr.a'], check=True)
# Existing external m0 oracles locate Lisp symbols through this map.
out.with_suffix(out.suffix + '.map').write_bytes(pathlib.Path(str(source) + '.map').read_bytes())
