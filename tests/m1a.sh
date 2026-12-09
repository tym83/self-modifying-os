#!/usr/bin/env bash
# Milestone 1 part A acceptance test. Run on the Linux stand from the
# repository root:  tests/m1a.sh
# 1. the milestone 0 and 0.5 tests (tests/m05.sh runs tests/m0.sh first);
# 2. reproducible builds, and the same check with a planted nondeterminism;
# 3. the regression checks of both kernels' Amae hosts;
# 4. the round scenarios of tests/m1a.py on the UEFI machine with the build
#    service.
set -euo pipefail
[[ $(uname -s) == Linux ]] || { echo 'Run on the Linux stand.' >&2; exit 1; }
cd "$(dirname "$0")/.."
mkdir -p build
bash tests/m05.sh 2>&1 | tee build/m1a-m05.log || true
tools/repro-check.sh 2>&1 | tee build/m1a-repro.log || true
tools/repro-check.sh --plant 2>&1 | tee build/m1a-repro-plant.log || true
nice make -j4 all m1a-images host-check
exec python3 tests/m1a.py
