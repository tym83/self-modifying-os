#!/usr/bin/env python3
"""Milestone 0.5 oracles: executable outputs, live mappings and snapshot bytes."""
from pathlib import Path
import struct
import json
import subprocess
import sys
import guest
import m0
import migration
import page_permissions

ROOT = Path(m0.ROOT)
MANIFEST = json.loads((ROOT / 'shared/wasm/expected.json').read_text())['modules']
CASE_COUNT = sum(len(module.get('cases') or [None]) for module in MANIFEST)

JOURNAL_BASE, JOURNAL_END = 0x08000000, 0x0FF00000
SEGMENTS, CKPT_SIZE = 3, 0x400000
SEG_BASE = JOURNAL_BASE + 0x2000 + SEGMENTS * CKPT_SIZE
SEG_SIZE = ((JOURNAL_END - SEG_BASE) // SEGMENTS) & ~0xFFF


def journal(qmp):
    """Walk the time kernel's journal from the oldest segment still in place
    (kernels/time/journal.c) and recompute every completed work item."""
    header = qmp.mem(JOURNAL_BASE, 8 * (6 + 2 * SEGMENTS))
    words = struct.unpack(f'<{6 + 2 * SEGMENTS}Q', header)
    magic, count, size, seg = words[:4]
    first, number = words[4:4 + SEGMENTS], words[4 + SEGMENTS:4 + 2 * SEGMENTS]
    assert magic == 0x4c414e524e4a4c46 and size < SEG_SIZE
    oldest = min((n for n in number if n != 2 ** 64 - 1 and n + SEGMENTS > seg), default=seg)
    pending = None
    cpus = set()
    completions = 0
    index = first[oldest % SEGMENTS]
    for n in range(oldest, seg + 1):
        slot = n % SEGMENTS
        assert number[slot] == n and first[slot] == index
        data = qmp.mem(SEG_BASE + slot * SEG_SIZE, SEG_SIZE if n < seg else size)
        offset = 0
        while index < count:
            magic, kind, length, clock, crc, pad = struct.unpack_from('<IHHQII', data, offset)
            assert magic == 0x4c4e524a and clock == index + 1 and pad == 0
            payload = data[offset + 24:offset + 24 + length]
            offset += (24 + length + 7) & ~7
            index += 1
            if kind == 7:
                assert pending is None
                pending = struct.unpack('<QQQII', payload)
                assert pending[3] == pending[0] % 2
            elif kind == 8:
                result = struct.unpack('<QQQII', payload)
                if pending is None and completions == 0:
                    continue  # dispatched in a segment that is gone
                assert pending and result[:2] == pending[:2] and result[3:] == pending[3:]
                value = result[1]
                for i in range(4096):
                    value = ((value ^ (value >> 17)) * 0x9e3779b97f4a7c15 + i) & ((1 << 64) - 1)
                assert result[2] == value
                cpus.add(result[3]); completions += 1; pending = None
            elif kind == 13:
                assert struct.unpack('<Q', payload)[0] == n + 1
                break
        if n == seg:
            assert offset == size
    assert index == count and cpus == {0, 1}
    return completions

def checks(com, qmp):
    for number, kernel in ((1, 'time'), (2, 'graph')):
        migration.wait(com[number], rf'CONF {kernel} done {CASE_COUNT}', 40)
        subprocess.run([sys.executable, str(ROOT / 'shared/wasm/kernel-results.py'), kernel, com[number].path], check=True)
    for engine in ('wasm3', 'iwasm'):
        assert f'{len(MANIFEST)} modules passed; 0 failed' in (ROOT / f'build/m05-host-{engine}.log').read_text()
    m0.report('2 conformance', True, f'host wasm3/iwasm and native time/graph pass all {len(MANIFEST)} modules; 37 exact f64 cases agree')
    migration.wait(com[1], r'HB kernel=time .*hears=time,graph', 40)
    qmp.cmd('stop')
    before = page_permissions.check(qmp)
    qmp.cmd('cont')
    for number in (1, 2):
        assert any('PAGES ' in line and 'allocations=2048' in line and 'frees=2048' in line for line in com[number].lines())
    migration.run(com, qmp)
    qmp.cmd('stop')
    after = page_permissions.check(qmp)
    completions = journal(qmp)
    qmp.cmd('cont')
    m0.report('3 partition memory', True, f'2048 allocation/free cycles per kernel; before: {before}; after takeover: {after}')
    assert any('REPLAY kernel=time' in line and 'match=yes' in line for line in com[1].lines())
    m0.report('4 journalled parallel work', True, f'{completions} independently recomputed completions on CPUs 0 and 1; forced-halt replay matches published hash')
    subprocess.run([str(ROOT / 'tools/check-inv2.sh'), 'build/time.elf', 'build/graph-g1.elf', 'build/graph-g2.elf'], check=True, cwd=ROOT)
    m0.report('7 invariant 2', True, 'all three images including embedded engines pass; planted violations rejected by m0')

def main():
    assert 'm0: 10/10 checks passed' in (ROOT / 'build/m05-m0.log').read_text()
    m0.report('1 milestone 0 regression', True, '10/10')
    guest.run('m05-run', checks)
    assert len(m0.results) == 7 and all(ok for _, ok in m0.results)
    print('m05: 7/7 checks passed', flush=True)

if __name__ == '__main__':
    main()
