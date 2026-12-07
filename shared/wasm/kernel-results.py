#!/usr/bin/env python3
"""Compare serial observations against the host-only conformance oracle."""
import json
from pathlib import Path
import re
import sys
from runner import TRAPS

kernel, logfile = sys.argv[1:]
manifest = json.loads(Path(__file__).with_name('expected.json').read_text())
cases = [(module, case) for module in manifest['modules']
         for case in (module.get('cases') or [None])]
text = Path(logfile).read_text(errors='replace')
records = {}
for match in re.finditer(r'^CONF ' + re.escape(kernel) + r' (\d+) (\w+)(?: ([^\r\n]*))?', text, re.M):
    index, outcome, value = match.groups()
    if int(index) in records:
        raise SystemExit('duplicate conformance record ' + index)
    records[int(index)] = (outcome, value or '')
failures = 0
for index, (module, case) in enumerate(cases):
    outcome, value = records.get(index, ('missing', ''))
    expected = module.get('outcome') if case is None else case['outcome']
    ok = outcome == expected
    if ok and expected == 'trap':
        ok = re.search(TRAPS[case['trap']], value, re.I) is not None
    if ok and expected == 'ok':
        returns = case.get('returns', [])
        want = returns[0]['value'] if returns else 0
        if 'abi' in module:
            want = module['abi']['returns']['amae_step']
        want = int(want, 0) if isinstance(want, str) else want
        mask = (1 << (32 if returns and returns[0]['type'] == 'i32' else 64)) - 1
        try:
            ok = int(value, 16) & mask == want & mask
        except ValueError:
            ok = False
    if not ok:
        failures += 1
        print(f'FAIL {kernel} case={index} {module["file"]} {case}: observed {outcome} {value}')
    if 'abi' in module:
        observed = re.findall(r'^ABI ' + re.escape(kernel) + r' ([^\r\n]*)', text, re.M)
        if observed != module['abi']['native_records']:
            failures += 1
            print(f'FAIL {kernel} native ABI transcript: {observed}')
if f'CONF {kernel} done {len(cases)}' not in text or len(records) != len(cases):
    failures += 1
    print(f'FAIL {kernel} incomplete conformance output')
print(f'{"FAIL" if failures else "PASS"} conformance {kernel}: {len(cases)} cases, {failures} failures')
raise SystemExit(bool(failures))
