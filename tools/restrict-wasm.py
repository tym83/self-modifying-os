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
            text = replace(text, 'u32 known = 0x09u;', 'u32 known = 0x01u;')
            text = replace(text, '_throwif(m3Err_wasmMalformed, flags > 7);', '_throwif(m3Err_wasmMalformed, flags > 3);')
            text = replace(text, '_throwif(m3Err_wasmMalformed, not IsRefType(BaseTypeOf(elemType)));',
                           '_throwif(m3Err_wasmMalformed, elemType != c_m3Type_funcref);')
            anchor = 'M3Result ReadType_TableType (IM3Module i_module, M3TableInfo* o_info, bytes_t* io_bytes, cbytes_t i_end)\n{\n    M3Result result = m3Err_none;'
            text = replace(text, anchor, anchor + '\n    _throwif(m3Err_wasmMalformed, i_module->numTables >= 1);')
            for target, call in (
                ('argTypes[a]', 'ParseValueType(io_module, &argTypes[a], io_bytes, i_end)'),
                ('ftype->types[r]', 'ParseValueType(io_module, &ftype->types[r], io_bytes, i_end)'),
                ('o_desc->type', 'ParseValueType(i_module, &o_desc->type, io_bytes, i_end)'),
                ('type', 'ParseValueType(io_module, &type, &i_bytes, i_end)'),
            ):
                anchor = f'_       ({call});'
                text = replace(text, anchor, anchor + f'\n        _throwif(m3Err_invalidTypeId, {target} < c_m3Type_i32 || {target} > c_m3Type_f64);')
        else:
            anchor = 'r = Read_opcode(&opcode, &v->wasm, v->wasmEnd);\n        if (M3_UNLIKELY(r)) return r;'
            text = replace(text, anchor, anchor + '\n        if (opcode == 0x12 || opcode == 0x13 || opcode == 0x1c || opcode == 0x25 || opcode == 0x26 || (opcode >= 0xc0 && opcode <= 0xc4) || (opcode >= 0xd0 && opcode <= 0xd2)) return m3Err_invalidTypeId;')
            anchor = 'case 0xfc:\n        {\n            u32 sub;\n            r = ReadLEB_u32(&sub, &v->wasm, v->wasmEnd);\n            if (r) return r;'
            text = replace(text, anchor, anchor + '\n            if (sub <= 7 || sub >= 15) return m3Err_invalidTypeId;')
            anchor = 'M3Result r = ReadLebSigned(&type, 33, &v->wasm, v->wasmEnd);\n    if (r) return r;'
            text = replace(text, anchor, anchor + '\n    if (type >= 0 || (type < -4 && type != -64)) return m3Err_invalidTypeId;')
            anchor = 'u8 normalized = BaseTypeOf(localType);'
            text = replace(text, anchor, anchor + '\n        if (normalized < c_m3Type_i32 || normalized > c_m3Type_f64) return m3Err_invalidTypeId;')
        dest = root / f'build/time-wasm3/m3_{name}.c'
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(text)
elif engine == 'wamr':
    text = (root / 'deps/wamr/core/iwasm/interpreter/wasm_loader.c').read_text()
    anchor = 'static bool\nis_byte_a_type(uint8 type)'
    text = replace(text, anchor, '#define is_valid_value_type_for_interpreter(t) ((t) >= VALUE_TYPE_F64 && (t) <= VALUE_TYPE_I32)\n\n' + anchor)
    anchor = 'read_leb_uint32(p, p_end, table_segment->mode);'
    text = replace(text, anchor, anchor + '''
            if (table_segment->mode > 3) {
                set_error_buf(error_buf, error_buf_size, "restricted element expression"); return false;
            }''')
    for field in ('declare_elem_type', 'table->table_type.elem_type'):
        anchor = field + ' = read_uint8(p);'
        text = replace(text, anchor, anchor + f'''\n    if ({field} != VALUE_TYPE_FUNCREF) {{
        set_error_buf(error_buf, error_buf_size, "restricted table type"); return false;
    }}''')
    for condition in ('module->import_table_count > 1', 'module->import_table_count + table_count > 1'):
        anchor = 'if (' + condition + ') {\n#if WASM_ENABLE_REF_TYPES == 0 && WASM_ENABLE_GC == 0'
        text = replace(text, anchor, 'if (' + condition + ') {\n#if 1')
    anchor = 'if (param_count > UINT16_MAX || result_count > UINT16_MAX) {'
    text = replace(text, anchor, 'if (param_count > UINT16_MAX || result_count > 1) {')
    anchor = '        switch (opcode) {\n            case WASM_OP_UNREACHABLE:\n                RESET_STACK();'
    text = replace(text, anchor, '''        if ((opcode >= 0xc0 && opcode <= 0xc4) || opcode == 0x1c || opcode == 0x25 || opcode == 0x26 || (opcode >= 0xd0 && opcode <= 0xd2)) {
            set_error_buf(error_buf, error_buf_size, "restricted opcode");
            goto fail;
        }
''' + anchor)
    anchor = '            case WASM_OP_MISC_PREFIX:\n            {\n                uint32 opcode1;\n\n                read_leb_uint32(p, p_end, opcode1);\n#if WASM_ENABLE_FAST_INTERP != 0'
    text = replace(text, anchor, anchor.removesuffix('\n#if WASM_ENABLE_FAST_INTERP != 0') + '''
                if (opcode1 <= 7 || opcode1 >= 15) {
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
