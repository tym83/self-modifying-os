#!/usr/bin/env python3
"""Build a model disk: one kernel's model weights on their own virtio disk.

  mkmodeldisk.py OUT --model ID [--lock tools/models.lock] [--dir MODELS]

Layout (shared/spec.md, model disks): sector 0 holds the header

  0   8  magic "SOMODEL1"
  8   8  size of the GGUF file in bytes
  16 32  SHA-256 of the GGUF file
  48 32  model id (NUL padded)

and the GGUF file starts at byte 4096. The header is only a guide for the
reader: the kernel hashes the bytes it read itself and compares the hash
with the one compiled in from tools/models.lock, never with the header.
The file is checked against the lock here as well, so a disk is never
built from weights the lock does not name.
"""
import argparse
import hashlib
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from modelslock import read_lock  # noqa: E402

MAGIC = b"SOMODEL1"
DATA = 4096


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--model", required=True)
    ap.add_argument("--lock", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "models.lock"))
    ap.add_argument("--dir", default=os.path.expanduser("~/m2/models"))
    a = ap.parse_args()
    m = read_lock(a.lock)["models"].get(a.model)
    if not m:
        sys.exit(f"mkmodeldisk: {a.model} is not in {a.lock}")
    path = os.path.join(a.dir, m["file"])
    h = hashlib.sha256()
    size = 0
    with open(path, "rb") as f:
        while True:
            b = f.read(1 << 22)
            if not b:
                break
            h.update(b)
            size += len(b)
    if h.hexdigest() != m["sha256"] or size != int(m["size"]):
        sys.exit(f"mkmodeldisk: {path} does not match the lock")
    head = MAGIC + struct.pack("<Q", size) + h.digest() + a.model.encode()[:32].ljust(32, b"\0")
    with open(a.out, "wb") as o, open(path, "rb") as f:
        o.write(head.ljust(DATA, b"\0"))
        while True:
            b = f.read(1 << 22)
            if not b:
                break
            o.write(b)
        pad = (-(DATA + size)) % 512
        o.write(b"\0" * pad)
    print(f"mkmodeldisk: {a.out} {a.model} {size} bytes")


if __name__ == "__main__":
    main()
