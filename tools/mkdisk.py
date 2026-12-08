#!/usr/bin/env python3
"""Build the two disks of the milestone-1 machine (shared/spec.md sections 8, 9).

  mkdisk.py boot OUT --loader LOADER.EFI
      a GPT disk with one EFI system partition (FAT16) holding the loader as
      \\EFI\\SELFOS\\LOADA.EFI, \\EFI\\SELFOS\\LOADB.EFI and \\EFI\\BOOT\\BOOTX64.EFI

  mkdisk.py lineage OUT --image KERNEL=ELF ... [--protocol WASM] [--source-hash HEX]
      the lineage disk: header, lead cell (leader time, standby graph), per
      kernel a slot cell pointing at slot 0 with generation 1, the images in
      slot 0, the protocol module, and one GENESIS record per kernel

  mkdisk.py lineage OUT ... --preset decided|accepted --next graph=ELF
      a test state after one round of the graph kernel: the round's records
      up to an accepting DECISION for generation 2 (decided), or also the
      image in slot 1 and a passed PROBATION (accepted)

Both outputs depend only on the inputs: fixed GUIDs, no timestamps, so the
boot media are byte-identical across builds (tools/repro-check.sh).
"""
import argparse
import hashlib
import json
import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lineage  # noqa: E402
from selfos_spec import C, crc32c, offset, pack  # noqa: E402

SECTOR = 512
KERNELS = {"time": 0, "graph": 1, "graphb": 2}


# ---------------------------------------------------------------- FAT16 + GPT
def guid(text):
    """Mixed-endian GUID bytes of a canonical GUID string."""
    a, b, c, d, e = text.split("-")
    return struct.pack("<IHH", int(a, 16), int(b, 16), int(c, 16)) + bytes.fromhex(d + e)


ESP_TYPE = guid("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")
DISK_GUID = guid("5E1F0500-0000-4000-8000-000000000001")
PART_GUID = guid("5E1F0500-0000-4000-8000-000000000002")


def fat16(files, sectors, hidden):
    """A FAT16 volume of `sectors` sectors with files {path: bytes}."""
    spc, reserved, nfats, root_entries = 4, 4, 2, 512
    root_sectors = root_entries * 32 // SECTOR
    fat_sectors = 1
    while True:
        data_sectors = sectors - reserved - nfats * fat_sectors - root_sectors
        clusters = data_sectors // spc
        need = (clusters + 2) * 2
        if fat_sectors * SECTOR >= need:
            break
        fat_sectors += 1
    assert 4085 <= clusters < 65525, clusters
    cluster_bytes = spc * SECTOR
    tree = {}
    for path, data in sorted(files.items()):
        node = tree
        parts = path.split("/")
        for p in parts[:-1]:
            node = node.setdefault(p, {})
        node[parts[-1]] = data
    fat = [0xFFF8, 0xFFFF]
    data_area = bytearray()

    def alloc(nbytes):
        n = max(1, -(-nbytes // cluster_bytes))
        first = len(fat)
        for i in range(n):
            fat.append(first + i + 1 if i < n - 1 else 0xFFFF)
        return first, n

    def name83(n):
        base, _, ext = n.upper().partition(".")
        return base.ljust(8)[:8].encode() + ext.ljust(3)[:3].encode()

    def entry(name, attr, cluster, size):
        # 1980-01-01 00:00 for every date and time: no build time in the image
        return struct.pack("<11sBBBHHHHHHHI", name, attr, 0, 0, 0, 0x21, 0x21, 0, 0, 0x21, cluster, size)

    def put(first, data):
        off = (first - 2) * cluster_bytes
        if len(data_area) < off + len(data):
            data_area.extend(bytes(off + len(data) - len(data_area)))
        data_area[off:off + len(data)] = data

    def build(node, parent):
        """Entries of a directory whose own cluster chain is allocated by the caller."""
        out = []
        for n in sorted(node):
            v = node[n]
            if isinstance(v, dict):
                first, count = alloc(cluster_bytes)
                sub = [entry(b".          ", 0x10, first, 0), entry(b"..         ", 0x10, parent, 0)]
                sub += build(v, first)
                blob = b"".join(sub)
                assert len(blob) <= cluster_bytes
                put(first, blob)
                out.append(entry(name83(n), 0x10, first, 0))
            else:
                first, count = alloc(len(v))
                put(first, v)
                out.append(entry(name83(n), 0x20, first, len(v)))
        return out

    root = [struct.pack("<11sB20s", b"SELFOS ESP ", 0x08, bytes(20))] + build(tree, 0)
    assert len(root) <= root_entries
    bpb = bytearray(SECTOR)
    bpb[0:3] = b"\xEB\x3C\x90"
    bpb[3:11] = b"SELFOS  "
    total16 = sectors if sectors < 65536 else 0
    struct.pack_into("<HBHBHHBHHHII", bpb, 11, SECTOR, spc, reserved, nfats, root_entries, total16, 0xF8,
                     fat_sectors, 63, 255, hidden, sectors if total16 == 0 else 0)
    struct.pack_into("<BBBI11s8s", bpb, 36, 0x80, 0, 0x29, 0x5E1F0500, b"SELFOS ESP ", b"FAT16   ")
    bpb[510:512] = b"\x55\xAA"
    fat_bytes = bytearray(fat_sectors * SECTOR)
    for i, v in enumerate(fat):
        struct.pack_into("<H", fat_bytes, 2 * i, v)
    vol = bytearray(sectors * SECTOR)
    vol[0:SECTOR] = bpb
    for i in range(nfats):
        o = (reserved + i * fat_sectors) * SECTOR
        vol[o:o + len(fat_bytes)] = fat_bytes
    ro = (reserved + nfats * fat_sectors) * SECTOR
    rb = b"".join(root)
    vol[ro:ro + len(rb)] = rb
    do = ro + root_sectors * SECTOR
    assert do + len(data_area) <= len(vol)
    vol[do:do + len(data_area)] = data_area
    return bytes(vol)


def gpt_disk(volume, total_sectors):
    first = 2048
    last = first + len(volume) // SECTOR - 1
    assert last <= total_sectors - 34
    disk = bytearray(total_sectors * SECTOR)
    mbr = bytearray(SECTOR)
    struct.pack_into("<B3sB3sII", mbr, 446, 0, b"\x00\x02\x00", 0xEE, b"\xFF\xFF\xFF", 1,
                     min(total_sectors - 1, 0xFFFFFFFF))
    mbr[510:512] = b"\x55\xAA"
    disk[0:SECTOR] = mbr
    entries = bytearray(128 * 128)
    name = "SELFOS ESP".encode("utf-16-le")
    struct.pack_into("<16s16sQQQ72s", entries, 0, ESP_TYPE, PART_GUID, first, last, 0, name)
    ecrc = zlib.crc32(entries)

    def header(cur, backup, entries_lba):
        h = bytearray(92)
        struct.pack_into("<8sIIIIQQQQ16sQIII", h, 0, b"EFI PART", 0x10000, 92, 0, 0, cur, backup, 34,
                         total_sectors - 34, DISK_GUID, entries_lba, 128, 128, ecrc)
        struct.pack_into("<I", h, 16, zlib.crc32(h))
        return bytes(h)

    disk[SECTOR:SECTOR + 92] = header(1, total_sectors - 1, 2)
    disk[2 * SECTOR:2 * SECTOR + len(entries)] = entries
    be = (total_sectors - 33) * SECTOR
    disk[be:be + len(entries)] = entries
    disk[(total_sectors - 1) * SECTOR:(total_sectors - 1) * SECTOR + 92] = header(total_sectors - 1, 1,
                                                                                  total_sectors - 33)
    disk[first * SECTOR:first * SECTOR + len(volume)] = volume
    return bytes(disk)


def make_boot(out, loader):
    data = open(loader, "rb").read()
    files = {"EFI/BOOT/BOOTX64.EFI": data, "EFI/SELFOS/LOADA.EFI": data, "EFI/SELFOS/LOADB.EFI": data}
    sectors = 65536
    vol = fat16(files, sectors, 2048)
    open(out, "wb").write(gpt_disk(vol, sectors + 2048 + 34))


# ---------------------------------------------------------------- lineage disk
def cell(name, **fields):
    raw = bytearray(pack(name, magic=C["CELL_MAGIC"], **fields))
    o = offset(name, "crc")
    struct.pack_into("<I", raw, o, crc32c(bytes(raw)))
    return bytes(raw)


def slot_header(kernel, generation, image):
    raw = bytearray(pack("so_slot_header", magic=C["SLOT_MAGIC"], kernel=kernel, generation=generation,
                         size=len(image), hash=hashlib.sha256(image).digest()))
    struct.pack_into("<I", raw, offset("so_slot_header", "crc"), crc32c(bytes(raw)))
    return bytes(raw)


def preset_round(chain, put, preset, nxt, source_hash):
    """The records of one accepted round of graph (generation 2 = NXT)."""
    img = open(nxt, "rb").read()
    src, ih = bytes.fromhex(source_hash), hashlib.sha256(img).digest()
    roles = dict(kernel=1, author=0, witness=2)
    recs = [dict(kind=C["LIN_ROUND"], round=1, **roles),
            dict(kind=C["LIN_BUILD"], round=1, generation=2, decision=C["ROLE_AUTHOR"], writer=0, source_hash=src,
                 image_hash=ih, image_size=len(img), reason=b"preset", **roles),
            dict(kind=C["LIN_BUILD"], round=1, generation=2, decision=C["ROLE_WITNESS"], writer=2, source_hash=src,
                 image_hash=ih, image_size=len(img), **roles),
            dict(kind=C["LIN_CHECK"], round=1, generation=2, decision=C["CHECK_PASS"], writer=2, source_hash=src,
                 image_hash=ih, task_class=1, reason=b"verdict pass", **roles),
            dict(kind=C["LIN_DECISION"], round=1, generation=2, decision=C["DECIDE_ACCEPT"], writer=0,
                 source_hash=src, image_hash=ih, image_size=len(img), reason=b"preset", **roles)]
    if preset == "accepted":
        recs.append(dict(kind=C["LIN_PROBATION"], round=1, kernel=1, generation=2,
                         decision=C["PROBATION_PASSED"], writer=0, reason=b"preset"))
        put(C["DISK_CELL_LBA"] + 2 * 1 + 1, cell("so_slot_cell", sequence=2, kernel=1, active=1, generation=[1, 2]))
        put(C["DISK_SLOT_LBA"] + 3 * C["DISK_SLOT_SECTORS"], slot_header(1, 2, img) + bytes(SECTOR - 64) + img)
    for fields in recs:
        r, raw = lineage.make_record(chain, **fields)
        why = lineage.rule(chain, r)
        assert why is None, why
        chain.append(r)
        put(C["DISK_LINEAGE_LBA"] + r["index"] * 4, raw)


def make_lineage(out, images, protocol, source_hash, preset=None, nxt=None, tasks=()):
    disk = bytearray(C["DISK_SECTORS"] * SECTOR)

    def put(lba, data):
        disk[lba * SECTOR:lba * SECTOR + len(data)] = data

    put(C["DISK_HEADER_LBA"], pack("so_disk_header", magic=C["DISK_MAGIC"], version=C["DISK_VERSION"],
                                   sectors=C["DISK_SECTORS"], slot_lba=C["DISK_SLOT_LBA"],
                                   slot_sectors=C["DISK_SLOT_SECTORS"], protocol_lba=C["DISK_PROTOCOL_LBA"],
                                   lineage_lba=C["DISK_LINEAGE_LBA"]))
    put(C["DISK_LEAD_LBA"], cell("so_lead_cell", sequence=1, leader=0, standby=1))
    chain = []
    for name in ("time", "graph", "graphb"):
        if name not in images:
            continue
        k = KERNELS[name]
        img = open(images[name], "rb").read()
        assert len(img) + SECTOR <= C["DISK_SLOT_SECTORS"] * SECTOR
        put(C["DISK_CELL_LBA"] + 2 * k, cell("so_slot_cell", sequence=1, kernel=k, active=0,
                                             generation=[1, 0]))
        put(C["DISK_SLOT_LBA"] + 2 * k * C["DISK_SLOT_SECTORS"], slot_header(k, 1, img) + bytes(SECTOR - 64) + img)
        r, raw = lineage.make_record(chain, kind=C["LIN_GENESIS"], kernel=k, generation=1, writer=k,
                                     source_hash=bytes.fromhex(source_hash), image_hash=hashlib.sha256(img).digest(),
                                     image_size=len(img), reason=b"genesis: built from the seed tree")
        chain.append(r)
        put(C["DISK_LINEAGE_LBA"] + r["index"] * 4, raw)
    if protocol:
        # the protocol module is recorded like a kernel image (section 9)
        mod = open(protocol, "rb").read()
        r, raw = lineage.make_record(chain, kind=C["LIN_GENESIS"], kernel=C["IMAGE_PROTOCOL"], generation=1, writer=0,
                                     source_hash=bytes.fromhex(source_hash), image_hash=hashlib.sha256(mod).digest(),
                                     image_size=len(mod), reason=b"genesis: the protocol module")
        chain.append(r)
        put(C["DISK_LINEAGE_LBA"] + r["index"] * 4, raw)
    for mask, params in tasks:
        # a task of the user: the kernels it may target and its parameters
        r, raw = lineage.make_record(chain, kind=C["LIN_TASK"], kernel=mask, writer=0,
                                     task_class=json.loads(params).get("class", 1), reason=params.encode())
        assert lineage.rule(chain, r) is None
        chain.append(r)
        put(C["DISK_LINEAGE_LBA"] + r["index"] * 4, raw)
    if preset:
        preset_round(chain, put, preset, nxt, source_hash)
    if protocol:
        assert len(mod) + SECTOR <= C["DISK_PROTOCOL_SECTORS"] * SECTOR
        put(C["DISK_PROTOCOL_LBA"], slot_header(C["IMAGE_PROTOCOL"], 1, mod) + bytes(SECTOR - 64) + mod)
    open(out, "wb").write(disk)


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("boot")
    b.add_argument("out")
    b.add_argument("--loader", required=True)
    lin = sub.add_parser("lineage")
    lin.add_argument("out")
    lin.add_argument("--image", action="append", default=[])
    lin.add_argument("--protocol")
    lin.add_argument("--source-hash", default="00" * 32)
    lin.add_argument("--preset", choices=["decided", "accepted"])
    lin.add_argument("--next")
    lin.add_argument("--task", action="append", default=[],
                     help="MASK:JSON, a task for rounds (spec section 9, TASK)")
    a = ap.parse_args()
    if a.cmd == "boot":
        make_boot(a.out, a.loader)
    else:
        images = dict(x.split("=", 1) for x in a.image)
        tasks = [(int(t.split(":", 1)[0]), t.split(":", 1)[1]) for t in a.task]
        make_lineage(a.out, images, a.protocol, a.source_hash, a.preset, a.next, tasks)


if __name__ == "__main__":
    main()
