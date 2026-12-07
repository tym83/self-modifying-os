#!/usr/bin/env bash
# All builds and executable checks belong on the Linux stand.
set -euo pipefail
[[ $(uname -s) == Linux ]] || { echo 'Run on the Linux stand.' >&2; exit 1; }
cd "$(dirname "$0")/.."
mkdir -p build
if [[ ! -x build/wasm3-current/wasm3 || ! -x build/wamr/iwasm || ! -x deps/wabt-1.0.36/bin/wat2wasm ]] ||
   ! grep -Eq '^WAMR_BUILD_REF_TYPES:[^=]*=1$' build/wamr/CMakeCache.txt; then
    sh tools/build-wasm-host.sh
fi
[[ $(git -C deps/wasm3 rev-parse HEAD) == 28ecb9af6d2040e474a70f7cb7f43666740141fb ]]
[[ $(git -C deps/wamr rev-parse HEAD) == 217ba3b10c41036f0e9727aa93c2a164dba35e5c ]]
export WAT2WASM="$PWD/deps/wabt-1.0.36/bin/wat2wasm"
export WASM_VALIDATE="$PWD/deps/wabt-1.0.36/bin/wasm-validate"
export WASM3_BIN="$PWD/build/wasm3-current/wasm3"
export IWASM_BIN="$PWD/build/wamr/iwasm"
nice tests/m0.sh | tee build/m05-m0.log
nice shared/wasm/run.sh wasm3 | tee build/m05-host-wasm3.log
nice shared/wasm/run.sh iwasm | tee build/m05-host-iwasm.log
nice python3 tests/m05.py
