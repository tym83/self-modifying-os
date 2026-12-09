#!/usr/bin/env python3
"""Assemble the real conformance binaries for both boot images.

The guest receives inputs and executable bytes, never expected result values.
Host tests retain expected.json as the independent oracle.
"""
import json
from pathlib import Path
import sys
import tempfile
ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'shared/wasm'))
from runner import Suite, PROFILE, DEFAULT_OFF, mutate_datacount

with tempfile.TemporaryDirectory(prefix='selfos-pack-') as tmp:
    suite = Suite('wasm3', tmp)
    output = ['/* Generated conformance inputs, not result oracles. */',
              '#include <stdint.h>',
              'struct wasm_case { const char *name; const unsigned char *bytes; unsigned size; const char *function; unsigned argc; uint64_t args[4]; unsigned limit, mode; };']
    descriptors = []
    for item in suite.expected['modules']:
        source = (ROOT / 'shared/wasm' / item['file']).read_text()
        flags = list(PROFILE)
        if item.get('feature'):
            feature = item['feature']
            if '--disable-' + feature in flags:
                flags.remove('--disable-' + feature)
            elif feature in DEFAULT_OFF:
                flags.append('--enable-' + feature)
            else:
                raise RuntimeError('unknown proposal ' + feature)
        binary = suite.assemble(source, flags).read_bytes()
        if item.get('mutation'):
            binary = mutate_datacount(binary, item['mutation'])
        cases = item.get('cases') or [{'export': '', 'args': []}]
        for case in cases:
            mode = 1 if item.get('outcome') == 'reject' else 2 if 'abi' in item else 0
            limit = case.get('memory_limit_pages', 16)
            data = binary
            index = len(descriptors)
            symbol = f'wasm_bytes_{index}'
            output.append('static const unsigned char ' + symbol + '[] = {\n' +
                          ','.join(str(b) for b in data) + '\n};')
            args = [int(a, 0) if isinstance(a, str) else a for a in case.get('args', [])]
            if len(args) > 4:
                raise RuntimeError('too many conformance arguments')
            words = ','.join(f'UINT64_C(0x{a % (1 << 64):x})' for a in args) or '0'
            name = item['file'] + ':' + case['export']
            descriptors.append('{' + f'{json.dumps(name)},{symbol},sizeof {symbol},'
                               f'{json.dumps(case["export"])},{len(args)},{{{words}}},{limit},{mode}' + '}')
    output.append('static const struct wasm_case wasm_cases[] = {\n' + ',\n'.join(descriptors) + '\n};')
    output.append(f'#define WASM_CASE_COUNT {len(descriptors)}')
    migration = suite.assemble((ROOT / 'shared/wasm/migration.wat').read_text(), PROFILE).read_bytes()
    output.append('static const unsigned char migration_bytes[] = {' + ','.join(str(b) for b in migration) + '};')
    destination = ROOT / 'build/wasm_cases.h'
    destination.parent.mkdir(exist_ok=True)
    destination.write_text('\n'.join(output) + '\n')
    print(f'packed {len(descriptors)} conformance inputs into {destination}')
