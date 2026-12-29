#!/bin/sh
# Build the model inference library for one kernel: ggml's CPU code from the
# pinned llama.cpp release, musl's mathematics and shared/infer, all
# freestanding, into build/infer-KERNEL/libinfer.a.
#
#   tools/build-infer.sh time|graph|host
#
# time:  the time kernel (no PIE)
# graph: the graph kernel's C (R14 and R15 belong to the Lisp runtime)
#
# The library uses the large code model: every address is an absolute
# 64-bit immediate, with no RIP-relative displacement. ggml has tens of
# thousands of loads of its constant tables; under the small model each
# carries a 32-bit displacement, and a change of layout elsewhere in the
# image (a new candidate) could line up an opcode, ModRM byte and
# displacement that read together as an address in the LAPIC page, which invariant 2 forbids in an image wherever it comes
# from (tools/checker/inv2.py, rule 6). Absolute addresses of the image
# never form such a window, so the image passes whatever its layout.
# host:  the same objects for the stand's own checks (tools/infer-host.c)
#
# Pinned (tools/models.lock): llama.cpp tag b13085, commit
# aa16847d7c49c1094d076dc8e1cdd2413b485a98, in deps/llama.cpp; musl 1.2.5 in
# deps/musl-1.2.5 from its release tarball. Code is built for
# $INFER_MARCH: x86-64-v2 (SSE4.2) by default, x86-64-v3 (AVX2, FMA, F16C)
# when the Makefile sees SELFOS_ACCEL=kvm; with AVX the model CPU's entry
# (shared/infer/worker.c) turns on AVX state with XSETBV before the first
# inference.
set -eu
[ "$(uname -s)" = Linux ] || { echo "build-infer: run on the stand" >&2; exit 1; }
cd "$(dirname "$0")/.."
K=$1
OUT=build/infer-$K
LL=deps/llama.cpp
MUSL=deps/musl-1.2.5
lock() { awk -v n="$1" '$1 == n { print $2 }' tools/models.lock; }
[ "$(git -C $LL rev-parse HEAD)" = "$(lock llama.cpp)" ] || { echo "build-infer: $LL is not the pinned commit" >&2; exit 1; }
[ -f $MUSL/VERSION ] && [ "$(cat $MUSL/VERSION)" = 1.2.5 ] || { echo "build-infer: no musl 1.2.5 in $MUSL" >&2; exit 1; }
mkdir -p "$OUT/obj"

BASE="-O2 -march=${INFER_MARCH:-x86-64-v2} -fno-stack-protector -fno-pie -mno-red-zone \
 -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -fno-strict-aliasing \
 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -ffile-prefix-map=$(pwd)=."
case $K in
time) BASE="$BASE -mcmodel=large" ;;
graph) BASE="$BASE -mcmodel=large -ffixed-r14 -ffixed-r15" ;;
host) ;;
*) echo "build-infer: kernel is time, graph or host" >&2; exit 1 ;;
esac
# the musl and ggml objects below are kept between builds while their source
# is older; a change of the flags (INFER_MARCH) must rebuild them all
if [ "$(cat $OUT/flags 2>/dev/null)" != "$BASE" ]; then
	rm -f $OUT/obj/*.o
	printf '%s' "$BASE" > $OUT/flags
fi
# ggml is compiled in hosted mode: its small memcpy calls (half-precision
# values) must become plain moves, and libstdc++'s containers are only
# declared in hosted mode. No hosted library is linked all the same: the
# library's undefined symbols are the kernel's and rt.c's.
CXXBASE=$BASE
# every allocation of ggml goes through shared/infer/rt.c: its objects'
# references to the C allocator are renamed after compiling
RENAME="--redefine-sym malloc=infer_malloc --redefine-sym free=infer_free --redefine-sym calloc=infer_calloc \
 --redefine-sym realloc=infer_realloc --redefine-sym posix_memalign=infer_posix_memalign \
 --redefine-sym aligned_alloc=infer_aligned_alloc"
mkdir -p $OUT/gen
# what ggml's CMake writes from ggml-version.h.in for this release
printf '#pragma once\n#define GGML_VERSION "1.2.0"\n#define GGML_COMMIT "aa16847"\n#define GGML_VERSION_MAJOR (1)\n#define GGML_VERSION_MINOR (2)\n#define GGML_VERSION_PATCH (0)\n' > $OUT/gen/ggml-version.h
# without the operating system macros ggml leaves out its Linux-only parts
# (backtraces through gdb, NUMA discovery, thread affinity)
GGML="-U__linux__ -U__linux -U__gnu_linux__ -U__unix__ -U__unix -D_GNU_SOURCE -DNDEBUG -DGGML_SCHED_MAX_COPIES=1 -I$OUT/gen \
 -I$LL/ggml/include -I$LL/ggml/src -I$LL/ggml/src/ggml-cpu"

# ---- musl's mathematics, with musl's own headers
if [ ! -f $MUSL/obj/include/bits/alltypes.h ]; then
	(cd $MUSL && CC=gcc ./configure --disable-shared > /dev/null && make obj/include/bits/alltypes.h obj/include/bits/syscall.h > /dev/null)
fi
MI="-nostdinc -I$MUSL/arch/x86_64 -I$MUSL/arch/generic -I$MUSL/obj/src/internal -I$MUSL/src/include \
 -I$MUSL/src/internal -I$MUSL/obj/include -I$MUSL/include"
for f in $MUSL/src/math/*.c; do
	b=$(basename "$f" .c)
	case $b in *l|*l_r|__*l|*128*) continue ;; esac   # long double variants are never called
	# log2's table holds a double whose bytes read as an address in the
	# LAPIC page (0xfee0003f), which invariant 2 forbids in an image; ggml
	# needs log2 only for whole head counts, and rt.c provides it
	case $b in log2) rm -f $OUT/obj/m_$b.o; continue ;; esac
	o=$OUT/obj/m_$b.o
	[ "$o" -nt "$f" ] || nice gcc -std=c99 -D_XOPEN_SOURCE=700 -ffreestanding -fexcess-precision=standard -frounding-math $BASE -w $MI -c "$f" -o "$o"
done

# ---- ggml
for f in ggml/src/ggml.c ggml/src/ggml-quants.c ggml/src/ggml-cpu/ggml-cpu.c ggml/src/ggml-cpu/quants.c \
	ggml/src/ggml-cpu/arch/x86/quants.c; do
	o=$OUT/obj/g_$(echo "$f" | tr / _ | sed 's/\.c$//').o
	[ "$o" -nt "$LL/$f" ] || { nice gcc -std=gnu11 $BASE $GGML -w -c "$LL/$f" -o "$o" && objcopy $RENAME "$o"; }
done
for f in ggml/src/ggml-cpu/ops.cpp ggml/src/ggml-cpu/vec.cpp ggml/src/ggml-cpu/binary-ops.cpp \
	ggml/src/ggml-cpu/unary-ops.cpp; do
	o=$OUT/obj/g_$(echo "$f" | tr / _ | sed 's/\.cpp$//').o
	[ "$o" -nt "$LL/$f" ] || { nice g++ -std=gnu++17 $CXXBASE $GGML -fno-exceptions -fno-rtti -fno-threadsafe-statics \
		-w -c "$LL/$f" -o "$o" && objcopy $RENAME "$o"; }
done

# ---- the runner and its runtime
# the kernels compile in the pins of their model set (tools/models.lock)
if [ "$K" != host ]; then
	python3 tools/modelslock.py header "${INFER_MODELS:-stand}" $OUT/gen/models-lock.h
fi
for f in shared/infer/*.c; do
	[ "$K" = host ] && [ "$(basename "$f")" = worker.c ] && continue
	o=$OUT/obj/i_$(basename "$f" .c).o
	nice gcc -std=gnu11 $BASE $GGML -Wall -Wextra -Werror -Wno-unused-parameter -c "$f" -o "$o"
done
nice g++ -std=gnu++17 $CXXBASE -fno-exceptions -fno-rtti -Wall -Werror -c shared/infer/rt-cxx.cpp -o $OUT/obj/i_rt-cxx.o

rm -f $OUT/libinfer.a
ar rcsD $OUT/libinfer.a $(ls $OUT/obj/*.o | LC_ALL=C sort)
echo "build-infer: $OUT/libinfer.a"
