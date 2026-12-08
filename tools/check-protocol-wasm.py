#!/usr/bin/env python3
"""Check the protocol module's interface (shared/spec.md section 6).

    tools/check-protocol-wasm.py build/protocol.wasm

The module must import exactly the seven functions of module `amae` with
their signatures, export `memory`, `amae_init`, `amae_alloc` and `amae_step`
and nothing else, and have exactly one mutable global (the stack pointer), so
that a snapshot is its memory alone. wasm-validate with the post-MVP features
turned off checks the instructions; this checks what it does not.
"""
import sys

I32, I64 = 0x7F, 0x7E
IMPORTS = {
    "letter_send": ((I32, I32, I32, I32), (I32,)),
    "timer_set": ((I64,), (I32,)),
    "lineage_read": ((I32, I32), (I32,)),
    "lineage_write": ((I32, I32, I32), (I32,)),
    "slot_stop": ((I32, I32), (I32,)),
    "slot_start": ((I32, I32, I32), (I32,)),
    "console": ((I32, I32, I32), ()),
}
EXPORTS = {"memory": 2, "amae_init": 0, "amae_alloc": 0, "amae_step": 0}


def leb(b, i):
    r = s = 0
    while True:
        x = b[i]
        i += 1
        r |= (x & 0x7F) << s
        s += 7
        if x < 0x80:
            return r, i


def name(b, i):
    n, i = leb(b, i)
    return b[i:i + n].decode(), i + n


def main(path):
    b = open(path, "rb").read()
    assert b[:8] == b"\0asm\1\0\0\0", "not a WebAssembly 1.0 module"
    i, types, imports, exports, mutable = 8, [], {}, {}, 0
    while i < len(b):
        sid = b[i]
        size, i = leb(b, i + 1)
        end = i + size
        if sid == 1:
            n, j = leb(b, i)
            for _ in range(n):
                assert b[j] == 0x60
                np_, j = leb(b, j + 1)
                params = tuple(b[j:j + np_])
                j += np_
                nr, j = leb(b, j)
                types.append((params, tuple(b[j:j + nr])))
                j += nr
        elif sid == 2:
            n, j = leb(b, i)
            for _ in range(n):
                mod, j = name(b, j)
                field, j = name(b, j)
                kind = b[j]
                j += 1
                assert kind == 0, f"import {mod}.{field} is not a function"
                t, j = leb(b, j)
                imports[(mod, field)] = types[t]
        elif sid == 6:
            n, j = leb(b, i)
            for _ in range(n):
                mutable += b[j + 1]
                j += 2
                while b[j] != 0x0B:
                    j += 1
                j += 1
        elif sid == 7:
            n, j = leb(b, i)
            for _ in range(n):
                field, j = name(b, j)
                exports[field] = b[j]
                _, j = leb(b, j + 1)
        i = end
    problems = []
    want = {("amae", k): v for k, v in IMPORTS.items()}
    if imports != want:
        problems.append(f"imports {sorted(imports)} differ from the seven of spec section 6")
    if exports != EXPORTS:
        problems.append(f"exports {sorted(exports)} differ from {sorted(EXPORTS)}")
    if mutable != 1:
        problems.append(f"{mutable} mutable globals, want only the stack pointer")
    for p in problems:
        print("check-protocol-wasm:", p, file=sys.stderr)
    if problems:
        return 1
    print(f"check-protocol-wasm: {path}: interface ok ({len(b)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
