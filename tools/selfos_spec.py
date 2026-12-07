"""Constants and structure layouts of shared/spec.md for the host tools.

The same parser as tools/gen-shared.py; a structure is packed and unpacked as
a dict of field name to integer (bytes for u8 arrays, lists for other arrays).
"""
import importlib.util
import os
import struct
import zlib  # noqa: F401  (kept for callers that want crc32; crc32c is below)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_spec = importlib.util.spec_from_file_location("gen_shared", os.path.join(ROOT, "tools", "gen-shared.py"))
_gen = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_gen)
_consts, _structs = _gen.parse(open(os.path.join(ROOT, "shared", "spec.md")).read())
_info = _gen.layout(_structs)
C = dict(_consts)
STRUCTS = {s["name"]: s for s in _structs}
FMT = {"u8": "B", "u16": "H", "u32": "I", "u64": "Q"}


def sizeof(name):
    return _info[name]["size"]


def offset(name, field):
    for (typ, count, n), off in zip(STRUCTS[name]["fields"], _info[name]["offsets"]):
        if n == field:
            return off
    raise KeyError(field)


def pack(name, **values):
    buf = bytearray(sizeof(name))
    for (typ, count, n), off in zip(STRUCTS[name]["fields"], _info[name]["offsets"]):
        if n not in values:
            continue
        v = values[n]
        if typ == "u8" and count:
            b = bytes(v)[:count]
            buf[off:off + len(b)] = b
        elif count:
            for i, x in enumerate(v):
                struct.pack_into("<" + FMT[typ], buf, off + i * _gen.PRIM[typ], x)
        else:
            struct.pack_into("<" + FMT[typ], buf, off, v)
    return bytes(buf)


def unpack(name, data):
    out = {}
    for (typ, count, n), off in zip(STRUCTS[name]["fields"], _info[name]["offsets"]):
        if typ not in FMT:
            continue
        if typ == "u8" and count:
            out[n] = bytes(data[off:off + count])
        elif count:
            out[n] = list(struct.unpack_from("<%d%s" % (count, FMT[typ]), data, off))
        else:
            out[n] = struct.unpack_from("<" + FMT[typ], data, off)[0]
    return out


_CRC32C = []
for _i in range(256):
    _c = _i
    for _ in range(8):
        _c = (_c >> 1) ^ 0x82F63B78 if _c & 1 else _c >> 1
    _CRC32C.append(_c)


def crc32c(data, crc=0):
    crc ^= 0xFFFFFFFF
    for b in data:
        crc = _CRC32C[(crc ^ b) & 0xFF] ^ (crc >> 8)
    return crc ^ 0xFFFFFFFF
