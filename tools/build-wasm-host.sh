#!/bin/sh
# Fetch and build the pinned comparison engines on the Linux stand only.
set -eu
[ "$(uname -s)" = Linux ] || { echo 'Run on the Linux stand.' >&2; exit 1; }
cd "$(dirname "$0")/.."
mkdir -p deps build
fetch() {
    directory=$1 repository=$2 revision=$3
    if [ ! -d "$directory/.git" ]; then
        git init "$directory"
        git -C "$directory" remote add origin "$repository"
    fi
    git -C "$directory" fetch --depth 1 origin "$revision"
    git -C "$directory" checkout --detach "$revision"
    [ "$(git -C "$directory" rev-parse HEAD)" = "$revision" ]
}
fetch deps/wasm3 https://github.com/wasm3/wasm3.git 28ecb9af6d2040e474a70f7cb7f43666740141fb
fetch deps/wamr https://github.com/bytecodealliance/wasm-micro-runtime.git 217ba3b10c41036f0e9727aa93c2a164dba35e5c
nice cmake -S deps/wasm3 -B build/wasm3-current -DBUILD_WASI=none -DCMAKE_BUILD_TYPE=Release
nice cmake --build build/wasm3-current -j4
nice cmake -S deps/wamr/product-mini/platforms/linux -B build/wamr \
    -DCMAKE_BUILD_TYPE=Release -DWAMR_BUILD_INTERP=1 -DWAMR_BUILD_FAST_INTERP=0 \
    -DWAMR_BUILD_AOT=0 -DWAMR_BUILD_JIT=0 -DWAMR_BUILD_FAST_JIT=0 \
    -DWAMR_BUILD_BULK_MEMORY=1 -DWAMR_BUILD_SIMD=0 -DWAMR_BUILD_REF_TYPES=1 \
    -DWAMR_BUILD_LIBC_WASI=0
nice cmake --build build/wamr -j4
if [ ! -x deps/wabt-1.0.36/bin/wat2wasm ]; then
    curl -fL https://github.com/WebAssembly/wabt/releases/download/1.0.36/wabt-1.0.36-ubuntu-20.04.tar.gz -o deps/wabt-1.0.36.tar.gz
    tar xf deps/wabt-1.0.36.tar.gz -C deps
fi
[ "$(deps/wabt-1.0.36/bin/wat2wasm --version)" = 1.0.36 ]
[ "$(deps/wabt-1.0.36/bin/wasm-validate --version)" = 1.0.36 ]
