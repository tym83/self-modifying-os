#!/bin/sh
# Build the kernel protocol (protocol/*.amae) into build/protocol.wasm.
#
#   tools/build-protocol.sh [OUT]          default OUT: build/protocol.wasm
#
# Run on the stand from the repository root. Inputs: the Amae compiler and
# runtime in deps/amae and the relations library in deps/bonds, both copied
# from the commits pinned in tools/amae.lock and checked here against the
# pinned git object ids. The build is reproducible: every clock the compiler
# reads is SOURCE_DATE_EPOCH, its history and author memory start empty, the
# C is compiled with path prefix maps, and nothing depends on the order of a
# directory listing. Pinned: clang and wasm-ld 18.1.3 (Ubuntu 24.04), WABT
# 1.0.36 for wasm-validate.
set -eu
cd "$(dirname "$0")/.."
ROOT=$(pwd)
OUT=${1:-build/protocol.wasm}
SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-1700000000}
WORK=build/protocol
mkdir -p "$WORK" "$(dirname "$OUT")"
export LC_ALL=C TZ=UTC

# ---- the pinned copies
lock() { awk -v n="$1" '$1 == n { print $4 }' tools/amae.lock; }
want=$(lock compiler); want=${want#tree:}
got=$(
	t=$(mktemp -d)
	trap 'rm -rf "$t"' EXIT
	GIT_DIR=$t/git GIT_WORK_TREE=deps/amae git init -q
	GIT_DIR=$t/git GIT_WORK_TREE=deps/amae git add -A -f .
	GIT_DIR=$t/git GIT_WORK_TREE=deps/amae git write-tree
)
[ "$got" = "$want" ] || { echo "build-protocol: deps/amae is tree $got, tools/amae.lock pins $want" >&2; exit 1; }
want=$(lock bonds); want=${want#blob:}
got=$(git hash-object deps/bonds/lib/bonds.amae)
[ "$got" = "$want" ] || { echo "build-protocol: deps/bonds is blob $got, tools/amae.lock pins $want" >&2; exit 1; }

# ---- the compiler: the seed gives its heart to compiler.amae, as `make` does
# in the Amae repository, with every clock fixed
A=deps/amae
fresh() { rm -f "$WORK/history.json" "$WORK/memory.json"; }
amae_env() {
	env AMAE_CLOCK="$SOURCE_DATE_EPOCH" AMAE_HISTORY="$ROOT/$WORK/history.json" \
		AMAE_MEMORY="$ROOT/$WORK/memory.json" "$@"
}
HOSTED="-std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -O2 -w -I$A/runtime"
cc $HOSTED $A/boot/tc.c $A/runtime/amae.c -o "$WORK/seed" -lm
fresh
amae_env AMAE_GIVE_HEART=1 "$WORK/seed" < $A/compiler.amae > "$WORK/tc-core.c"
cc $HOSTED "$WORK/tc-core.c" $A/runtime/amae.c -o "$WORK/tc-core" -lm

# ---- the protocol to C. The hosted platform is named because only it
# accepts `hear world`; protocol/platform.c is the platform the module runs on.
fresh
amae_env AMAE_PLATFORM=hosted AMAE_DIR="$ROOT/protocol" AMAE_LIB="$ROOT/deps/bonds/lib" \
	"$WORK/tc-core" < protocol/protocol.amae > "$WORK/protocol.c" 2> "$WORK/compile.err" || true
# the compiler names a mistake on standard error; nothing may be said there
if [ -s "$WORK/compile.err" ]; then cat "$WORK/compile.err" >&2; exit 1; fi

# ---- C to WebAssembly 1.0 with bulk memory and mutable globals only
WCC="clang-18 --target=wasm32-unknown-unknown -mcpu=mvp -mbulk-memory -mmutable-globals -ffreestanding
	-nostdlib -fno-builtin -fno-stack-protector -Oz -std=c11 -w -ffile-prefix-map=$ROOT=."
R=$A/runtime
objects=
for src in "$WORK/protocol.c" $R/core/runtime.c $R/lib/mem.c $R/lib/num.c $R/lib/fmt.c $R/lib/builtins.c \
	$R/wasm/events.c protocol/alloc.c protocol/platform.c; do
	obj=$WORK/$(basename "$(dirname "$src")")-$(basename "$src" .c).o
	$WCC -I$R -c "$src" -o "$obj"
	objects="$objects $obj"
done
clang-18 --target=wasm32-unknown-unknown -mcpu=mvp -c $R/wasm/entry.s -o "$WORK/entry.o"
wasm-ld-18 --no-entry --stack-first --strip-all -z stack-size=262144 \
	--export=amae_init --export=amae_alloc --export=amae_step \
	$objects "$WORK/entry.o" -o "$OUT"

# ---- the module must load in the strict MVP engines of every kernel
WABT=deps/wabt-1.0.36/bin
$WABT/wasm-validate --disable-saturating-float-to-int --disable-sign-extension --disable-multi-value \
	--disable-reference-types --disable-simd "$OUT"
python3 tools/check-protocol-wasm.py "$OUT"
sha256sum "$OUT"
