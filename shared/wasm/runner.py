#!/usr/bin/env python3
"""Contract host for the pinned engine CLIs; only Python's standard library."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent
# WABT 1.0.36 defaults. Bulk memory and mutable globals are already enabled.
# The other proposals are OFF by default and have no --disable-* CLI option.
PROFILE = [
    '--disable-sign-extension', '--disable-saturating-float-to-int',
    '--disable-multi-value', '--disable-reference-types', '--disable-simd',
]
DEFAULT_OFF = {
    'threads', 'exceptions', 'tail-call', 'memory64', 'multi-memory',
    'extended-const', 'function-references', 'gc', 'relaxed-simd',
    'annotations', 'code-metadata',
}
TRAPS = {
    'table-out-of-bounds': r'out of bounds table access|table index out of bounds|out of bounds table|undefined element',
    'memory-out-of-bounds': r'out of bounds memory access|memory access out of bounds',
    'integer-divide-by-zero': r'integer divide by zero|integer division by zero',
    'integer-overflow': r'integer overflow',
    'invalid-conversion-to-integer': r'invalid conversion to integer|invalid conversion to integer from NaN',
    'unreachable': r'unreachable',
    'indirect-call-type-mismatch': r'indirect call type mismatch|indirect call signature mismatch',
    'stack-exhaustion': r'stack overflow|call stack exhausted|stack exhaustion',
}


class Failure(Exception):
    pass


def process(argv, timeout=15):
    try:
        p = subprocess.run([str(a) for a in argv], stdin=subprocess.DEVNULL,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           encoding='utf-8', errors='replace', timeout=timeout,
                           env={**os.environ, 'LC_ALL': 'C'})
    except (OSError, subprocess.TimeoutExpired) as e:
        raise Failure(f'{argv[0]}: {e}') from e
    if p.returncode < 0:
        raise Failure(f'{argv[0]} crashed with signal {-p.returncode}: {p.stdout[-2000:]}')
    return p.returncode, p.stdout


def checked(argv):
    code, out = process(argv)
    if code:
        raise Failure(f'command failed ({code}): {argv}\n{out[-4000:]}')
    return out


def uleb(value):
    out = bytearray()
    while True:
        byte = value & 127
        value >>= 7
        out.append(byte | (128 if value else 0))
        if not value:
            return bytes(out)


class Reader:
    def __init__(self, data):
        self.data, self.pos = data, 0

    def take(self, n):
        result = self.data[self.pos:self.pos + n]
        if len(result) != n:
            raise Failure('truncated fixture binary')
        self.pos += n
        return result

    def uint(self):
        result = 0
        for shift in range(0, 35, 7):
            byte = self.take(1)[0]
            result |= (byte & 127) << shift
            if byte < 128:
                return result
        raise Failure('invalid fixture u32 LEB')

    def name(self):
        return self.take(self.uint()).decode('utf-8')


def sections(binary):
    r = Reader(binary)
    if r.take(8) != b'\0asm\1\0\0\0':
        raise Failure('invalid wasm header')
    result = []
    while r.pos < len(binary):
        kind = r.take(1)[0]
        result.append((kind, r.take(r.uint())))
    return result


def binary_of(parts):
    return b'\0asm\1\0\0\0' + b''.join(bytes([k]) + uleb(len(p)) + p for k, p in parts)


def mutate_datacount(binary, mutation):
    parts = sections(binary)
    counts = [(k, p) for k, p in parts if k == 12]
    if len(counts) != 1 or counts[0][1] != b'\x01':
        raise Failure('fixture must have exactly one DataCount with value 1')
    if mutation == 'missing':
        parts = [(k, p) for k, p in parts if k != 12]
    elif mutation == 'wrong-count':
        parts = [(k, b'\x02' if k == 12 else p) for k, p in parts]
    elif mutation == 'duplicate':
        i = next(i for i, (k, _) in enumerate(parts) if k == 12)
        parts.insert(i, counts[0])
    elif mutation == 'after-code':
        parts = [(k, p) for k, p in parts if k != 12]
        i = next(i for i, (k, _) in enumerate(parts) if k == 10)
        parts.insert(i + 1, counts[0])
    else:
        raise Failure(f'unknown mutation {mutation}')
    return binary_of(parts)


def cap_memory(binary, limit):
    """Implement the contract host's start-time limit, without changing code."""
    if not 1 <= limit <= 65536:
        raise Failure('invalid page limit')
    result = []
    for kind, payload in sections(binary):
        if kind == 5:
            r = Reader(payload)
            if r.uint() != 1:
                raise Failure('host profile requires one defined memory')
            flags, minimum = r.uint(), r.uint()
            if flags not in (0, 1):
                raise Failure('unexpected memory flags after validation')
            maximum = min(r.uint(), limit) if flags else limit
            if minimum > maximum:
                raise Failure('initial memory exceeds start-time limit')
            if r.pos != len(payload):
                raise Failure('unexpected memory payload')
            payload = b'\x01\x01' + uleb(minimum) + uleb(maximum)
        result.append((kind, payload))
    return binary_of(result)


def check_abi(binary, abi):
    """Check the original, unlinked binary's exact import and export types."""
    parts = dict(sections(binary))
    r = Reader(parts[1])
    types = []
    names = {0x7f: 'i32', 0x7e: 'i64'}
    for _ in range(r.uint()):
        if r.take(1) != b'\x60':
            raise Failure('unexpected ABI type')
        params = [names[b] for b in r.take(r.uint())]
        returns = [names[b] for b in r.take(r.uint())]
        types.append('(' + ','.join(params) + ')->' + (','.join(returns) or '()'))
    r = Reader(parts[2])
    imports, function_types = {}, []
    for _ in range(r.uint()):
        module, name, kind = r.name(), r.name(), r.take(1)[0]
        if module != abi['module'] or kind != 0 or name in imports:
            raise Failure('unexpected ABI import')
        index = r.uint()
        function_types.append(index)
        imports[name] = types[index]
    if imports != abi['imports']:
        raise Failure(f'ABI imports differ: {imports}')
    r = Reader(parts[3])
    function_types += [r.uint() for _ in range(r.uint())]
    r = Reader(parts[7])
    exports = {}
    for _ in range(r.uint()):
        name, kind, index = r.name(), r.take(1)[0], r.uint()
        if kind == 0:
            exports[name] = types[function_types[index]]
        elif kind == 2 and index == 0:
            exports[name] = 'memory'
        else:
            raise Failure('unexpected ABI export')
    if exports != abi['exports']:
        raise Failure(f'ABI exports differ: {exports}')


def inject(source, fragment):
    before, end = source.rsplit(')', 1)
    if end.strip():
        raise Failure('unexpected text after module')
    return before + '\n' + fragment + '\n)\n'


class Suite:
    def __init__(self, engine, temporary):
        self.expected = json.loads((ROOT / 'expected.json').read_text())
        self.engine, self.work = engine, Path(temporary)
        self.wat2wasm = os.environ.get('WAT2WASM', 'wat2wasm')
        self.validator = os.environ.get('WASM_VALIDATE', 'wasm-validate')
        self.sequence = 0
        self.versions = set()

    def preflight(self):
        for program in (self.wat2wasm, self.validator):
            version = checked([program, '--version']).strip()
            if version != self.expected['toolchain']['wabt']:
                raise Failure(f'{program}: need WABT 1.0.36, got {version!r}')
            help_text = checked([program, '--help'])
            if not all(flag in help_text for flag in PROFILE):
                raise Failure(f'{program}: missing pinned profile flags')
        self.engine_version(self.engine)

    def executable(self, engine):
        if engine not in ('wasm3', 'iwasm', 'amae'):
            raise Failure(f'unknown engine: {engine}')
        return os.environ.get(engine.upper() + '_BIN', engine)

    def engine_version(self, engine):
        if engine in self.versions:
            return
        exe = self.executable(engine)
        version = checked([exe, '--version'])
        if engine != 'amae':
            pinned = self.expected['toolchain'][engine]
            if not re.search(r'(?<![\d.])' + re.escape(pinned) + r'(?![\d.])', version):
                raise Failure(f'{engine}: need {pinned}, got {version.strip()!r}')
        self.versions.add(engine)
        print(f'ENGINE {engine}: {version.splitlines()[0]}')

    def assemble(self, source, flags=None):
        self.sequence += 1
        wat = self.work / f'{self.sequence}.wat'
        wasm = wat.with_suffix('.wasm')
        wat.write_text(source)
        checked([self.wat2wasm, *(PROFILE if flags is None else flags), wat, '-o', wasm])
        return wasm

    def validate(self, wasm, flags=None):
        return process([self.validator, *(PROFILE if flags is None else flags), wasm])

    def valid(self, wasm):
        code, out = self.validate(wasm)
        if code:
            raise Failure(f'positive validation failed: {out}')

    def invoke(self, engine, wasm, case):
        self.engine_version(engine)
        exe = self.executable(engine)
        stack = self.expected['stack_bytes']
        if engine == 'iwasm':
            command = [exe, '--interp', f'--stack-size={stack}', '--heap-size=0', '-f', case['export'], wasm]
        else:
            command = [exe, '--stack-size', str(stack), '--func', case['export'], wasm]
        code, output = process(command + [str(int(a, 0) if isinstance(a, str) else a)
                                          for a in case.get('args', [])],
                               self.expected['timeout_seconds'])
        if case['outcome'] == 'trap':
            if code != 1 or not re.search(TRAPS[case['trap']], output, re.I):
                raise Failure(f'expected trap {case["trap"]}, exit={code}: {output[-2000:]}')
            # A tool/loader failure must never masquerade as an execution trap.
            if re.search(r'unknown option|invalid option|repl_load:|load module failed', output, re.I):
                raise Failure(f'loader/tool failure instead of trap: {output[-2000:]}')
            return None
        if code:
            raise Failure(f'expected success, exit={code}: {output[-2000:]}')
        expected = case['returns']
        if engine == 'iwasm':
            found = re.findall(r'(?m)^\s*(0x[0-9a-fA-F]+|[-+]?\d+):(i32|i64)\s*$', output)
            actual = [(kind, int(value, 16) if value.startswith('0x') else int(value))
                      for value, kind in found]
        else:
            values = re.findall(r'(?m)^Result: ([-+]?\d+)\s*$', output)
            actual = [(expected[i]['type'] if i < len(expected) else '?', int(value))
                      for i, value in enumerate(values)]
        wanted = [(item['type'], int(item['value'], 0) if isinstance(item['value'], str)
                   else item['value']) for item in expected]
        def normalized(values):
            return [(kind, value % (1 << {'i32': 32, 'i64': 64}[kind])) for kind, value in values]
        if len(actual) != len(wanted) or normalized(actual) != normalized(wanted):
            raise Failure(f'return mismatch: expected {wanted}, got {actual}: {output[-2000:]}')
        return actual[0][1] if actual else None

    def rejection(self, item, source):
        flags = list(PROFILE)
        feature = item.get('feature')
        if feature:
            disable = '--disable-' + feature
            if disable in flags:
                flags.remove(disable)
            elif feature in DEFAULT_OFF:
                flags.append('--enable-' + feature)
            else:
                raise Failure(f'no assembly flags for {feature}')
        wasm = self.assemble(source, flags)
        code, out = self.validate(wasm, flags)
        if code:
            raise Failure(f'reject fixture is invalid even with proposal enabled: {out}')
        if 'mutation' in item:
            wasm.write_bytes(mutate_datacount(wasm.read_bytes(), item['mutation']))
        code, out = self.validate(wasm)
        if code != 1 or not re.search(r'error:|error at|invalid|unexpected', out, re.I):
            raise Failure(f'expected validation rejection, exit={code}: {out}')
        if re.search(r'unknown option|unrecognized option|unable to open|no such file', out, re.I):
            raise Failure(f'tool failure instead of rejection: {out}')
        print(f'PASS {item["file"]}: reject at contract load gate')

    def module(self, item):
        source = (ROOT / item['file']).read_text()
        if item.get('outcome') == 'reject':
            self.rejection(item, source)
            return
        original = self.assemble(source)
        self.valid(original)
        if item.get('require_datacount'):
            if [p for k, p in sections(original.read_bytes()) if k == 12] != [b'\x01']:
                raise Failure('missing or incorrect DataCount in positive fixture')
        if 'abi' in item:
            check_abi(original.read_bytes(), item['abi'])
            # All imports in this fixture are single-line declarations. Remove
            # exactly those seven lines, then insert typed host implementations.
            source, count = re.subn(r'^  \(import "amae"[^\n]+\n', '', source, flags=re.M)
            if count != 7:
                raise Failure('ABI fixture import count changed')
            source = inject(source, (ROOT / 'fixtures/abi-host.wat.inc').read_text())
            original = self.assemble(source)
            self.valid(original)
        for i, case in enumerate(item['cases']):
            wasm = self.work / f'case-{self.sequence}-{i}.wasm'
            wasm.write_bytes(cap_memory(original.read_bytes(), case.get('memory_limit_pages', 16)))
            self.valid(wasm)
            self.invoke(self.engine, wasm, case)
            print(f'PASS {item["file"]}:{case["export"]}{case.get("args", [])}')
        if 'snapshot' in item:
            self.snapshot(item, source, original)

    def snapshot(self, item, source, original):
        peer = os.environ.get('SNAPSHOT_PEER', 'iwasm' if self.engine == 'wasm3' else 'wasm3')
        if peer == self.engine:
            raise Failure('snapshot requires a different destination engine')
        self.engine_version(peer)
        spec = item['snapshot']
        n = spec['steps_before']
        checkpoint = next(c for c in item['cases'] if c['args'] == [n])
        reference = next(c for c in item['cases'] if c['args'] == [n + 1])
        for sender, receiver in ((self.engine, peer), (peer, self.engine)):
            compressed = self.invoke(sender, original, checkpoint)
            expected_next = self.invoke(sender, original, reference)
            # read_state() proved that EVERY omitted byte is zero. Reconstruct
            # and restore the entire linear memory, not just the live prefix.
            snapshot = (compressed % (1 << 64)).to_bytes(spec['live_bytes'], 'little')
            snapshot += bytes([spec['tail_byte']]) * (spec['pages'] * 65536 - len(snapshot))
            escaped = ''.join(f'\\{byte:02x}' for byte in snapshot)
            fragment = f'''(data $snapshot "{escaped}")
  (func (export "resume") (result i64)
    (memory.init $snapshot (i32.const 0) (i32.const 0) (i32.const {len(snapshot)}))
    (data.drop $snapshot)
    (if (i32.ne (call $step (i32.const 0) (i32.const 0))
      (i32.const {spec['next_step_return']})) (then unreachable))
    (call $state))'''
            restored = self.assemble(inject(source, fragment))
            self.valid(restored)
            resume = {'export': 'resume', 'args': [], 'outcome': 'ok',
                      'returns': [{'type': 'i64', 'value': spec['next_state']}]}
            actual = self.invoke(receiver, restored, resume)
            if actual != expected_next:
                raise Failure(f'snapshot diverged: {actual} != {expected_next}')
            print(f'PASS snapshot {sender} -> {receiver}: {len(snapshot)} bytes, step {n + 1}')


def main():
    if len(sys.argv) != 2 or sys.argv[1] not in ('wasm3', 'iwasm', 'amae'):
        print('Usage: run.sh <wasm3|iwasm|amae>', file=sys.stderr)
        return 2
    failures = []
    with tempfile.TemporaryDirectory(prefix='amae-wasm-') as directory:
        suite = Suite(sys.argv[1], directory)
        suite.preflight()
        listed = {item['file'] for item in suite.expected['modules']}
        present = {str(path.relative_to(ROOT)) for path in (ROOT / 'modules').glob('*.wat')}
        if listed != present or len(listed) != len(suite.expected['modules']):
            raise Failure('manifest and modules disagree (missing or duplicate entry)')
        for item in suite.expected['modules']:
            try:
                suite.module(item)
            except (Failure, KeyError, ValueError, IndexError) as e:
                failures.append(item['file'])
                print(f'FAIL {item["file"]}: {e}', file=sys.stderr)
    print(f'{len(suite.expected["modules"]) - len(failures)} modules passed; {len(failures)} failed')
    print('Scope: CLI contract host; ABI uses an in-module host fixture. See README.')
    return 1 if failures else 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (Failure, OSError, ValueError, KeyError) as error:
        print(f'ERROR: {error}', file=sys.stderr)
        sys.exit(2)
