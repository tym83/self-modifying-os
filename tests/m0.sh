#!/bin/sh
# Milestone 0 acceptance test. Run on the stand VM from the repository root:
#   tests/m0.sh
# Builds everything, builds the planted bad objects for the invariant-2
# check, boots the machine in QEMU and runs the checks of tests/m0.py.
set -eu
cd "$(dirname "$0")/.."
nice make -j4 all
tools/check-shared.sh
mkdir -p build/inv2
for s in tests/inv2/*.S; do
	n=$(basename "$s" .S)
	gcc -c -DHANDOFF_BIN='"build/handoff.bin"' "$s" -o "build/inv2/$n.o"
	ld -nostdlib -static -Ttext=0x01100000 -z noexecstack -o "build/inv2/$n.elf" "build/inv2/$n.o"
done
exec python3 tests/m0.py
