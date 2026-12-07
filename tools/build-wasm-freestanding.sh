#!/bin/sh
# Build the wasm3 core without a host runtime. Link-time GC removes unused APIs.
set -eu
[ "$(uname -s)" = Linux ] || exit 1
cd "$(dirname "$0")/.."
[ "$(git -C deps/wasm3 rev-parse HEAD)" = 28ecb9af6d2040e474a70f7cb7f43666740141fb ]
mkdir -p build/time-wasm3
python3 tools/restrict-wasm.py wasm3
for name in bind code compile core deterministic env exec function info module parse snapshot validate xxh64; do
    source="deps/wasm3/source/m3_$name.c"
    case "$name" in parse|validate) source="build/time-wasm3/m3_$name.c" ;; esac
    nice gcc -O2 -std=gnu11 -ffreestanding -fno-builtin -fno-pie -fno-stack-protector \
      -fno-asynchronous-unwind-tables -mno-red-zone -ffunction-sections -fdata-sections \
      -U__linux__ -U__unix__ -U__unix -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -Dd_m3GuardedMemory=0 \
      -Dd_m3HasRefTypes=0 -Dd_m3HasExtendedConst=0 -Dd_m3HasMultiMemory=0 \
      -Dd_m3HasMemory64=0 -Dd_m3HasCompactImports=0 -Dd_m3HasWideArithmetic=0 \
      -Dd_m3HasAtomics=0 -Dd_m3HasExceptionHandling=0 -Dd_m3HasTypedRefs=0 \
      -Dd_m3HasStackSwitching=0 -Dd_m3HasSnapshots=0 \
      -DM3_THREAD_LOCAL= -DM3_HAS_THREAD_LOCAL=0 -Dd_m3MaxNativeStack=1048576 \
      -DNDEBUG -Ideps/wasm3/source -c "$source" \
      -o "build/time-wasm3/m3_$name.o"
done
ar rcs build/time-wasm3/libm3.a build/time-wasm3/*.o
