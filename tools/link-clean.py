#!/usr/bin/env python3
"""Link a kernel image whose bytes invariant 2 accepts.

  link-clean.py OUT LD-COMMAND...

The checker of invariant 2 (tools/checker/inv2.py) rejects an image in
which any bytes, wherever they come from, read as the opcode of a VMX, SVM
or GETSEC instruction or as an address in the LAPIC page. In code built for
the small code model, the 32-bit displacements of RIP-relative operands
depend on the distance between the code and its constants, so a change of
layout anywhere (a new candidate) can produce such bytes by chance. This
links with the constants at the usual place (RODATA_PAD = 0), runs the
unchanged checker and, only when it rejects the image for such bytes,
links again with the constants moved by a few cache lines, in a fixed
order, so the build stays reproducible. An image that no padding cures is
left as linked at padding 0 for the checks to reject."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "checker"))
import inv2  # noqa: E402

PADS = [0] + [64 * i for i in range(1, 32)]
CHANCE = ("opcode bytes of", "names an address in the LAPIC page")


def main():
    out, cmd = sys.argv[1], sys.argv[2:]
    first = None
    for pad in PADS:
        subprocess.run(cmd + [f"--defsym=RODATA_PAD={pad:#x}"], check=True)
        problems = inv2.check_image(out, inv2.load_areas())
        if not problems:
            if pad:
                print(f"link-clean: {out} links clean with the constants moved by {pad:#x} bytes")
            return 0
        if first is None:
            first = problems
        if not all(any(c in p for c in CHANCE) for p in problems):
            break  # a problem no layout causes: leave it to the checks
    subprocess.run(cmd + ["--defsym=RODATA_PAD=0"], check=True)
    print(f"link-clean: {out}: {first[0]}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
