#!/usr/bin/env python3
"""Apply the kernel's MVP + bulk-memory profile to pinned engine validators.

Only build copies are changed. Fail closed if upstream source no longer matches.
The host command-line engines keep their original sources.
"""
from pathlib import Path
import sys

root = Path(__file__).resolve().parent.parent
engine = sys.argv[1]

def replace(source, old, new):
    if source.count(old) != 1:
        raise SystemExit('validator patch anchor is not unique: ' + old)
    return source.replace(old, new)

if engine == 'wasm3':
    for name in ('parse', 'validate'):
        text = (root / f'deps/wasm3/source/m3_{name}.c').read_text()
        if name == 'parse':
            anchor = '_   (ReadLEB_u32(&numRets, io_bytes, i_end));'
            text = replace(text, anchor, anchor + '\n    _throwif(m3Err_invalidTypeId, numRets > 1);')
        else:
            anchor = 'r = Read_opcode(&opcode, &v->wasm, v->wasmEnd);\n        if (M3_UNLIKELY(r)) return r;'
            text = replace(text, anchor, anchor + '\n        if (opcode == 0x12 || opcode == 0x13 || (opcode >= 0xc0 && opcode <= 0xc4)) return m3Err_invalidTypeId;')
            anchor = 'case 0xfc:\n        {\n            u32 sub;\n            r = ReadLEB_u32(&sub, &v->wasm, v->wasmEnd);\n            if (r) return r;'
            text = replace(text, anchor, anchor + '\n            if (sub <= 7) return m3Err_invalidTypeId;')
            anchor = 'M3Result r = ReadLebSigned(&type, 33, &v->wasm, v->wasmEnd);\n    if (r) return r;'
            text = replace(text, anchor, anchor + '\n    if (type >= 0) return m3Err_invalidTypeId;')
        dest = root / f'build/time-wasm3/m3_{name}.c'
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(text)
elif engine == 'wamr':
    text = (root / 'deps/wamr/core/iwasm/interpreter/wasm_loader.c').read_text()
    anchor = 'if (param_count > UINT16_MAX || result_count > UINT16_MAX) {'
    text = replace(text, anchor, 'if (param_count > UINT16_MAX || result_count > 1) {')
    anchor = '        switch (opcode) {\n            case WASM_OP_UNREACHABLE:\n                RESET_STACK();'
    text = replace(text, anchor, '''        if (opcode >= 0xc0 && opcode <= 0xc4) {
            set_error_buf(error_buf, error_buf_size, "restricted opcode");
            goto fail;
        }
''' + anchor)
    anchor = '            case WASM_OP_MISC_PREFIX:\n            {\n                uint32 opcode1;\n\n                read_leb_uint32(p, p_end, opcode1);\n#if WASM_ENABLE_FAST_INTERP != 0'
    text = replace(text, anchor, anchor.removesuffix('\n#if WASM_ENABLE_FAST_INTERP != 0') + '''
                if (opcode1 <= 7) {
                    set_error_buf(error_buf, error_buf_size, "restricted opcode");
                    goto fail;
                }
#if WASM_ENABLE_FAST_INTERP != 0''')
    anchor = '                    /* Resolve the leb128 encoded type index as block type */'
    text = replace(text, anchor, '''                    set_error_buf(error_buf, error_buf_size, "restricted block type");
                    goto fail;
''' + anchor)
    dest = root / 'build/graph-wamr/wasm_loader.c'
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_text(text)
else:
    raise SystemExit('unknown engine: ' + engine)
