#!/bin/sh
# Reproducible builds (milestone 1 brief, item 1): build the same source tree
# twice, in two directories at different paths and at different times, and
# compare the SHA-256 of every image and boot medium. On a mismatch, run
# diffoscope on the differing pair and fail.
#
#   tools/repro-check.sh [--plant]
#
# --plant puts a real nondeterminism into the source of both copies (the
# current time in nanoseconds inside time's boot banner); the check must then
# fail. Run on the stand from the repository root. Pinned: diffoscope 259
# (Ubuntu 24.04 diffoscope-minimal), plus the toolchain pinned in the Makefile.
set -eu
cd "$(dirname "$0")/.."
ROOT=$(pwd)
PLANT=0
[ "${1:-}" = "--plant" ] && PLANT=1
v=$(diffoscope --version 2>/dev/null || true)
[ "$v" = "diffoscope 259" ] || { echo "repro-check: need diffoscope 259, have '$v'"; exit 2; }
WORK=$(mktemp -d /tmp/repro.XXXXXX)
A=$WORK/a/src
B=$WORK/b/a/much/longer/path/src
ARTIFACTS="build/handoff.bin build/time.elf build/graph-g1.elf build/graph-g2.elf build/graphb-g1.elf build/graphb-g2.elf
build/selfos.iso build/m1a/loader.efi build/m1a/boot.img build/m1a/lineage.img build/protocol.wasm"
for d in "$A" "$B"; do
	mkdir -p "$d"
	tar c --exclude=./build --exclude=./.git . | tar x -C "$d"
	if [ $PLANT = 1 ]; then
		sed -i "s/time: cold boot, multiboot2/time: cold boot $(date +%s%N), multiboot2/" "$d/kernels/time/boot.c"
	fi
done
build() {
	(cd "$1" && nice make -j4 all m1b-images >"$1.log" 2>&1) || { tail -20 "$1.log"; exit 2; }
}
build "$A"
sleep 2
build "$B"
bad=0
for f in $ARTIFACTS; do
	a=$(sha256sum <"$A/$f" | cut -d" " -f1)
	b=$(sha256sum <"$B/$f" | cut -d" " -f1)
	if [ "$a" = "$b" ]; then
		echo "repro same $a $f"
	else
		echo "repro DIFF $a $b $f"
		diffoscope --text "$WORK/diff-$(basename "$f").txt" "$A/$f" "$B/$f" >/dev/null 2>&1 || true
		head -40 "$WORK/diff-$(basename "$f").txt"
		bad=1
	fi
done
if [ $bad = 0 ]; then
	cd "$ROOT" && chmod -R u+w "$WORK" && find "$WORK" -delete
	echo "repro ok: two builds at different paths and times are byte-identical"
	exit 0
fi
echo "repro FAIL: builds differ; diffoscope reports kept in $WORK"
exit 1
