#!/usr/bin/env python3
"""Drive real module transfers and inspect memory/debt outside the guest."""
import hashlib
import os
import struct
import time
import m0

C = m0.C

def wait(port, pattern, timeout=90, start=0):
    _, match = port.wait(pattern, timeout, start)
    if match is None:
        raise AssertionError(f'timeout: {pattern}; tail={port.lines()[-12:]}')
    return match

def field(data, name, fmt='I'):
    return struct.unpack_from('<' + fmt, data, C['so-snapshot-' + name])[0]

def snapshot(qmp, address):
    header = qmp.mem(address, C['sizeof-so-snapshot'])
    assert field(header, 'magic', 'Q') == C['snapshot-magic']
    size = field(header, 'memory-bytes')
    debt_size = field(header, 'debt-bytes')
    assert size <= C['snapshot-slot-size'] - len(header) - debt_size
    payload = qmp.mem(address + len(header), debt_size + size)
    checksum = 14695981039346656037
    for byte in payload:
        checksum = ((checksum ^ byte) * 1099511628211) & ((1 << 64) - 1)
    assert checksum == field(header, 'checksum', 'Q')
    assert qmp.mem(address, len(header)) == header
    return header, payload[:debt_size], payload[debt_size:]

def expected_memory():
    memory = bytearray(65536)
    struct.pack_into('<I', memory, 0, 3000)
    struct.pack_into('<Q', memory, 8, 7 * 3000 * 3001 // 2)
    struct.pack_into('<III', memory, 16, 1, 1, 1)
    return bytes(memory)

def finished(com, qmp, run):
    match = wait(com[1], rf'SNAP kernel=0 run={run} .*steps=3000 phase=3 target=0 address=([0-9a-f]+)')
    header, debt, memory = snapshot(qmp, int(match[1], 16))
    assert memory == expected_memory(), 'full memory differs from independent counter oracle'
    for name in ('timer-count', 'request-count', 'in-count', 'out-count', 'more'):
        assert struct.unpack_from('<I', debt, C['so-module-debt-' + name])[0] == 0, name
    return hashlib.sha256(memory).hexdigest()

def run(com, qmp):
    wait(com[1], r'HB kernel=time .*hears=time,graph', 40)
    com[1].send('baseline\r')
    reference = finished(com, qmp, 1)
    print('reference memory sha256=' + reference, flush=True)
    com[1].send('migrate\r')
    first = wait(com[1], r'SNAP kernel=0 run=2 .*steps=1000 phase=2 target=1 address=([0-9a-f]+)')
    header, debt, memory = snapshot(qmp, int(first[1], 16))
    for name in ('timer-count', 'request-count', 'in-count'):
        assert struct.unpack_from('<I', debt, C['so-module-debt-' + name])[0] == 1, name
    assert struct.unpack_from('<I', memory)[0] == 1000
    wait(com[2], r'RESTORE kernel=1 run=2 .*steps=1000')
    wait(com[2], r'SNAP kernel=1 run=2 .*steps=2000 phase=2 target=0')
    wait(com[1], r'RESTORE kernel=0 run=2 .*steps=2000')
    assert finished(com, qmp, 2) == reference
    output = 'MODULE console stream=1 bytes=' + expected_memory()[:32].hex()
    assert com[1].lines().count(output) == 2
    m0.report('5 bidirectional migration', True,
              f'1000 wasm3 + 1000 WAMR + 1000 wasm3; memory sha256={reference}; timer/letter/answer each once')

    com[1].send('migrate halt\r')
    live = wait(com[1], r'MODULE instance kernel=0 run=3 memory=([0-9a-f]+)')
    checkpoint_line = wait(com[1], r'SNAP kernel=0 run=3 .*steps=1000 phase=1 target=0 address=([0-9a-f]+)')
    _, checkpoint_debt, _ = snapshot(qmp, int(checkpoint_line[1], 16))
    for name in ('timer-count', 'request-count', 'in-count'):
        assert struct.unpack_from('<I', checkpoint_debt, C['so-module-debt-' + name])[0] == 1, name
    time.sleep(0.3)
    com[1].send('halt\r')
    halted = wait(com[1], r'HALT kernel=time index=(\d+) hash=([0-9a-f]{64})', 5)
    status = qmp.mem(C['status-base'], C['sizeof-so-status'])
    published_index = struct.unpack_from('<Q', status, C['so-status-published-index'])[0]
    published_hash = status[C['so-status-published-hash']:C['so-status-published-hash'] + 32].hex()
    assert published_index == int(halted[1]) and published_hash == halted[2]
    live_count = struct.unpack('<I', qmp.mem(int(live[1], 16), 4))[0]
    source = []
    for slot in range(2):
        address = C['context-base'] + slot * C['snapshot-slot-size']
        h = qmp.mem(address, C['sizeof-so-snapshot'])
        if field(h, 'run', 'Q') == 3:
            source.append((field(h, 'sequence', 'Q'), address))
    _, address = max(source)
    header, debt, memory = snapshot(qmp, address)
    checkpoint = field(header, 'steps')
    assert 0 <= live_count - checkpoint < 100
    wait(com[2], rf'RESTORE kernel=1 run=3 .*steps={checkpoint}', 30)
    replayed = wait(com[1], r'REPLAY kernel=time entries=(\d+) .*published=([0-9a-f]{64}) replayed=([0-9a-f]{64}) match=yes', 30)
    assert int(replayed[1]) == published_index and replayed[2] == replayed[3] == published_hash
    assert finished(com, qmp, 3) == reference
    assert com[1].lines().count(output) == 3
    m0.report('6 halted-source migration', True,
              f'stopped at {live_count}, restored {checkpoint}, lost {live_count-checkpoint} < 100; memory sha256={reference}')

if __name__ == '__main__':
    import guest
    guest.run('migration-run', run)
