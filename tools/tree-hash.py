#!/usr/bin/env python3
"""The source hash of a tree (shared/spec.md section 11).

SHA-256 over, for every regular file in byte order of its path relative to
the tree root: the path, a NUL byte, the size as 8 little-endian bytes and
the contents. Directories named build, .git and __pycache__ are skipped.

  tree-hash.py DIR [SUBDIR...]   prints the hex digest; with SUBDIRs only
                                 the files under them count
"""
import hashlib
import os
import struct
import sys

SKIP = {"build", ".git", "__pycache__"}


def files(root, subdirs=None):
    out = []
    starts = [os.path.join(root, s) for s in subdirs] if subdirs else [root]
    for start in starts:
        if os.path.isfile(start):
            out.append(os.path.relpath(start, root))
            continue
        for dirpath, dirnames, names in os.walk(start):
            dirnames[:] = sorted(d for d in dirnames if d not in SKIP)
            for n in names:
                p = os.path.join(dirpath, n)
                if os.path.isfile(p) and not os.path.islink(p):
                    out.append(os.path.relpath(p, root))
    return sorted(set(out), key=lambda p: p.encode())


def tree_hash(root, subdirs=None):
    h = hashlib.sha256()
    for rel in files(root, subdirs):
        data = open(os.path.join(root, rel), "rb").read()
        h.update(rel.encode() + b"\0" + struct.pack("<Q", len(data)) + data)
    return h.hexdigest()


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: tree-hash.py DIR [SUBDIR...]")
    print(tree_hash(sys.argv[1], sys.argv[2:] or None))
