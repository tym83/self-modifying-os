#!/usr/bin/env python3
"""Walk live hardware page tables through QMP; trust the partition table only."""
import re
import struct
from m0 import C


def check(qmp):
    table = qmp.mem(C['ptable-addr'], C['sizeof-so-ptable'])
    def field(data, struct_name, name, fmt):
        return struct.unpack_from('<' + fmt, data, C[f'{struct_name}-{name}'])[0]
    regions = []
    for i in range(field(table, 'so-ptable', 'nregion', 'B')):
        offset = C['so-ptable-regions'] + i * C['sizeof-so-region']
        data = table[offset:offset + C['sizeof-so-region']]
        base = field(data, 'so-region', 'base', 'Q')
        regions.append((base, base + field(data, 'so-region', 'size', 'Q'),
                        field(data, 'so-region', 'writer', 'B'),
                        field(data, 'so-region', 'readers', 'B')))
    registers = qmp.cmd('human-monitor-command', **{'command-line': 'info registers -a'})
    roots = {}
    for block in re.split(r'\nCPU#', '\n' + registers)[1:]:
        cpu = int(block.split('\n', 1)[0])
        roots[cpu] = int(re.search(r'CR3=([0-9a-f]+)', block).group(1), 16) & ~4095
    cache = {}
    def entries(address):
        if address not in cache:
            cache[address] = struct.unpack('<512Q', qmp.mem(address, 4096))
        return cache[address]
    def walk(address, level, writable=True):
        for entry in entries(address):
            if not entry & 1:
                continue
            write = writable and bool(entry & 2)
            physical = entry & 0x000ffffffffff000
            if level == 1 or (level in (2, 3) and entry & 128):
                length = 1 << (12 + (level - 1) * 9)
                yield physical & ~(length - 1), length, write
            else:
                yield from walk(physical, level - 1, write)
    leaves = 0
    for kernel in (0, 1):
        offset = C['so-ptable-parts'] + kernel * C['sizeof-so-partition']
        data = table[offset:offset + C['sizeof-so-partition']]
        base = field(data, 'so-partition', 'base', 'Q')
        end = base + field(data, 'so-partition', 'size', 'Q')
        cpus = data[C['so-partition-apic-ids']:C['so-partition-apic-ids'] + field(data, 'so-partition', 'ncpus', 'B')]
        for cpu in cpus:
            maps = list(walk(roots[cpu], 4))
            for physical, length, writable in maps:
                leaves += 1
                if base <= physical and physical + length <= end:
                    continue
                region = next((r for r in regions if r[0] <= physical and physical + length <= r[1]), None)
                if region is None:
                    raise AssertionError(f'CPU{cpu}: foreign mapping {physical:x}+{length:x}')
                writer = region[2] in (kernel, C['kernel-all'])
                if writable != writer or not (writer or region[3] & (1 << kernel)):
                    raise AssertionError(f'CPU{cpu}: permission mismatch {physical:x}+{length:x}, writable={writable}, region={region}')
            # A missing mapping is not evidence of correct read-only sharing.
            for lo, hi, writer, readers in regions:
                if writer not in (kernel, C['kernel-all']) and not readers & (1 << kernel):
                    continue
                covered = sum(max(0, min(hi, p+n) - max(lo, p)) for p, n, _ in maps)
                if covered != hi - lo:
                    raise AssertionError(f'CPU{cpu}: shared region {lo:x} is missing or aliased')
    return f'{leaves} leaf mappings on four CPUs checked against partition writers/readers'
