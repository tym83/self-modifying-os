#!/usr/bin/env python3
"""Invariant 2 of the design (section 6.7) on kernel images: a front end of
the invariant checker (tools/checker/inv2.py, where the rules are described).
Exit status 0 means every image passes."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "checker"))
import inv2  # noqa: E402

if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: check_inv2.py IMAGE...")
    sys.exit(inv2.main(sys.argv[1:]))
