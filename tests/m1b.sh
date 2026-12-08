#!/usr/bin/env bash
# Milestone 1 part B acceptance test. Run on the Linux stand from the
# repository root:  tests/m1b.sh
# 1. tests/m1a.sh: milestones 0 and 0.5, reproducible builds (now with
#    build/protocol.wasm), the Amae host checks and the part-A scenarios on
#    the test fixtures of tests/rounds/;
# 2. the golden tests of the protocol module (tests/protocol/golden.py);
# 3. the scenarios of tests/m1b.py on the UEFI machine, decided by the
#    protocol in protocol/ (build/protocol.wasm).
set -euo pipefail
[[ $(uname -s) == Linux ]] || { echo 'Run on the Linux stand.' >&2; exit 1; }
cd "$(dirname "$0")/.."
mkdir -p build
if [[ -z ${M1B_ONLY:-} ]]; then
	bash tests/m1a.sh 2>&1 | tee build/m1b-m1a.log || true
fi
nice make -j4 all m1b-images host-check
# the golden tests' host runs the module in wasmtime (pinned)
[[ -x deps/venv/bin/python ]] || { python3 -m venv deps/venv && deps/venv/bin/pip install -q wasmtime==27.0.2; }
exec deps/venv/bin/python tests/m1b.py
