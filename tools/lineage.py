#!/usr/bin/env python3
"""Host oracle of the lineage disk (shared/spec.md section 9).

  lineage.py verify DISK      check every record of the chain; print the
                              chain length and the head, or where it breaks
  lineage.py dump DISK        one line per record
  lineage.py cells DISK       the active lead cell and slot cells
  lineage.py corrupt DISK I   flip one byte of record I (a test helper)

This is an implementation independent of the kernels' (shared/machine/):
it recomputes every hash, every summary and every append rule from the
records alone. Exit status 0 when the whole written chain verifies.
"""
import hashlib
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from selfos_spec import C, crc32c, offset, pack, sizeof, unpack  # noqa: E402

SECTOR = C["SECTOR_SIZE"]
REC = C["LINEAGE_RECORD_SIZE"]
KINDS = {C["LIN_GENESIS"]: "GENESIS", C["LIN_ROUND"]: "ROUND", C["LIN_BUILD"]: "BUILD", C["LIN_CHECK"]: "CHECK",
         C["LIN_DECISION"]: "DECISION", C["LIN_PROBATION"]: "PROBATION", C["LIN_LEAD"]: "LEAD",
         C["LIN_TASK"]: "TASK"}
# kernel 2 under the name the Makefile's THIRD gives it
NAMES = {0: "time", 1: "graph", 2: "graph-b" if os.environ.get("THIRD", "relations") in ("graph-b", "graphb") else "relations"}
ZERO = bytes(32)


def record_hash(raw):
    return hashlib.sha256(raw[:C["LINEAGE_HASHED"]]).digest()


def summary(prev, r):
    """The summary fields a record must carry, from its predecessor's summary."""
    if prev is None:
        s = {"sum_round": 0, "sum_open": 0, "sum_target": 0, "sum_author": 0, "sum_witness": 0,
             "sum_leader": 0, "sum_standby": 1, "sum_generation": [0, 0, 0]}
    else:
        s = {k: (list(v) if isinstance(v, list) else v) for k, v in prev.items() if k.startswith("sum_")}
    k = r["kind"]
    if k == C["LIN_GENESIS"] and r["kernel"] < 3:
        s["sum_generation"][r["kernel"]] = r["generation"]
    elif k == C["LIN_ROUND"]:
        s.update(sum_round=r["round"], sum_open=1, sum_target=r["kernel"], sum_author=r["author"],
                 sum_witness=r["witness"])
    elif k == C["LIN_DECISION"]:
        s["sum_open"] = 0
        if r["decision"] == C["DECIDE_ACCEPT"]:
            s["sum_generation"][r["kernel"]] = r["generation"]
    elif k == C["LIN_PROBATION"] and r["decision"] == C["PROBATION_ROLLED_BACK"]:
        s["sum_generation"][r["kernel"]] = r["generation"]
    elif k == C["LIN_LEAD"]:
        s.update(sum_leader=r["author"], sum_standby=r["witness"])
    return s


def rule(chain, r):
    """None if the owner may append record r after chain, else the reason."""
    prev = chain[-1] if chain else None
    k = r["kind"]
    if k not in KINDS:
        return f"unknown kind {k}"
    if k == C["LIN_GENESIS"]:
        ok = r["kernel"] < 3 or r["kernel"] == C["IMAGE_PROTOCOL"]
        return None if r["generation"] == 1 and ok else "genesis must be generation 1"
    if k == C["LIN_TASK"]:
        return None if r["kernel"] and r["kernel"] < 8 else "a task names the kernels it may target"
    if prev is None:
        return "the chain starts with GENESIS records"
    rnd = [x for x in chain if x["kind"] in (C["LIN_ROUND"], C["LIN_BUILD"], C["LIN_CHECK"])
           and x["round"] == prev["sum_round"]]
    if k == C["LIN_ROUND"]:
        if prev["sum_open"]:
            return "a round is open"
        if r["round"] != prev["sum_round"] + 1:
            return f"round {r['round']} is not {prev['sum_round'] + 1}"
        if len({r["kernel"], r["author"], r["witness"]}) != 3 or max(r["kernel"], r["author"], r["witness"]) > 2:
            return "target, author and witness must be three different kernels"
        return None
    if k in (C["LIN_BUILD"], C["LIN_CHECK"], C["LIN_DECISION"]):
        if not prev["sum_open"] or r["round"] != prev["sum_round"]:
            return "no such open round"
        if r["kernel"] != prev["sum_target"]:
            return "not the round's target"
    if k == C["LIN_BUILD"]:
        want = prev["sum_author"] if r["decision"] == C["ROLE_AUTHOR"] else prev["sum_witness"]
        return None if r["writer"] == want else "BUILD writer is not the round's author or witness"
    if k == C["LIN_CHECK"]:
        return None if r["writer"] == prev["sum_witness"] else "CHECK writer is not the round's witness"
    if k == C["LIN_DECISION"]:
        if r["author"] != prev["sum_author"] or r["witness"] != prev["sum_witness"]:
            return "roles differ from the round's"
        if r["writer"] not in (prev["sum_author"], prev["sum_witness"]):
            return "only the author or the witness decides"
        if r["decision"] == C["DECIDE_ACCEPT"]:
            if r["generation"] != prev["sum_generation"][r["kernel"]] + 1:
                return "accepted generation is not the next one"
            ab = [x for x in rnd if x["kind"] == C["LIN_BUILD"] and x["decision"] == C["ROLE_AUTHOR"]
                  and x["source_hash"] == r["source_hash"] and x["image_hash"] == r["image_hash"]]
            wb = [x for x in rnd if x["kind"] == C["LIN_BUILD"] and x["decision"] == C["ROLE_WITNESS"]
                  and x["source_hash"] == r["source_hash"] and x["image_hash"] == r["image_hash"]]
            ck = [x for x in rnd if x["kind"] == C["LIN_CHECK"] and x["decision"] == C["CHECK_PASS"]
                  and x["image_hash"] == r["image_hash"]]
            if not (ab and wb and ck):
                return "accept needs matching author and witness builds and a passing check"
        return None
    if k == C["LIN_PROBATION"]:
        if r["decision"] == C["PROBATION_PASSED"]:
            return None if r["generation"] == prev["sum_generation"][r["kernel"]] else "not the running generation"
        named = [x for x in chain if x["kernel"] == r["kernel"] and x["generation"] == r["generation"] and
                 (x["kind"] == C["LIN_GENESIS"] or x["kind"] == C["LIN_DECISION"] and
                  x["decision"] == C["DECIDE_ACCEPT"])]
        return None if named else "rollback to a generation never accepted"
    if k == C["LIN_LEAD"]:
        if r["author"] == r["witness"] or max(r["author"], r["witness"]) > 2:
            return "bad lead roles"
        if r["writer"] == prev["sum_leader"] and r["author"] != r["writer"]:
            if prev["sum_open"]:
                return "a planned lead switch while a round is open"
        return None
    return None


def read_chain(disk):
    """(records, problem): the valid prefix of the chain and why it ends."""
    data = open(disk, "rb").read()
    base = C["DISK_LINEAGE_LBA"] * SECTOR
    chain, prev_hash = [], ZERO
    for i in range(C["LINEAGE_MAX"]):
        raw = data[base + i * REC: base + (i + 1) * REC]
        r = unpack("so_lineage_record", raw)
        if r["magic"] == 0 and not any(raw):
            return chain, None
        if r["magic"] != C["LINEAGE_MAGIC"] or r["version"] != C["LINEAGE_VERSION"]:
            return chain, f"record {i}: bad magic or version"
        if r["index"] != i:
            return chain, f"record {i}: index {r['index']}"
        if r["prev_hash"] != prev_hash:
            return chain, f"record {i}: prev_hash does not match record {i - 1}"
        if record_hash(raw) != r["hash"]:
            return chain, f"record {i}: hash does not match its contents"
        why = rule(chain, r)
        if why:
            return chain, f"record {i}: breaks the append rule: {why}"
        want = summary(chain[-1] if chain else None, r)
        got = {k: r[k] for k in want}
        if got != want:
            return chain, f"record {i}: summary {got} is not {want}"
        chain.append(r)
        prev_hash = r["hash"]
    return chain, None


def make_record(chain, **fields):
    """A complete record appended after chain (index, prev hash, summary, hash)."""
    r = {"magic": C["LINEAGE_MAGIC"], "version": C["LINEAGE_VERSION"], "index": len(chain),
         "prev_hash": chain[-1]["hash"] if chain else ZERO}
    r.update(fields)
    for k in ("kind", "round", "kernel", "generation", "author", "witness", "decision", "writer", "task_class",
              "image_size"):
        r.setdefault(k, 0)
    r.setdefault("reason", b"")
    r["reason_length"] = len(r["reason"])
    r.setdefault("trust", b"")
    r["trust_length"] = len(r["trust"])
    r.update(summary(chain[-1] if chain else None, r))
    raw = pack("so_lineage_record", **r)
    r["hash"] = record_hash(raw)
    raw = raw[:C["LINEAGE_HASHED"]] + r["hash"]
    return unpack("so_lineage_record", raw), raw


def describe(r):
    k = KINDS.get(r["kind"], "?")
    s = (f"{r['index']:4d} {k:9s} round={r['round']} kernel={NAMES.get(r['kernel'])} gen={r['generation']} "
         f"author={NAMES.get(r['author'])} witness={NAMES.get(r['witness'])} decision={r['decision']} "
         f"writer={NAMES.get(r['writer'])} image={r['image_hash'].hex()[:16]} "
         f"sum=round{r['sum_round']}{'open' if r['sum_open'] else ''} gens={r['sum_generation']} "
         f"lead={NAMES.get(r['sum_leader'])}/{NAMES.get(r['sum_standby'])}")
    if r["reason_length"]:
        s += " reason=" + r["reason"][:r["reason_length"]].decode(errors="replace")
    return s


def active_cell(data, lba, name):
    cells = []
    for j in range(2):
        raw = data[(lba + j) * SECTOR:(lba + j) * SECTOR + sizeof(name)]
        c = unpack(name, raw)
        z = bytearray(raw)
        o = offset(name, "crc")
        z[o:o + 4] = bytes(4)
        if c["magic"] == C["CELL_MAGIC"] and crc32c(bytes(z)) == c["crc"]:
            cells.append((c["sequence"], j, c))
    return max(cells, key=lambda x: x[0]) if cells else None


def main(argv):
    if len(argv) < 2:
        sys.exit(__doc__)
    cmd, disk = argv[0], argv[1]
    if cmd == "verify":
        chain, problem = read_chain(disk)
        if problem:
            print(f"lineage BROKEN after {len(chain)} records: {problem}")
            return 1
        h = chain[-1]
        print(f"lineage ok records={len(chain)} head={h['hash'].hex()} round={h['sum_round']} "
              f"open={h['sum_open']} generations={h['sum_generation']} leader={NAMES[h['sum_leader']]} "
              f"standby={NAMES[h['sum_standby']]}")
        return 0
    if cmd == "dump":
        chain, problem = read_chain(disk)
        for r in chain:
            print(describe(r))
        if problem:
            print(f"BROKEN: {problem}")
        return 1 if problem else 0
    if cmd == "cells":
        data = open(disk, "rb").read()
        lead = active_cell(data, C["DISK_LEAD_LBA"], "so_lead_cell")
        print("lead", None if not lead else f"cell={lead[1]} seq={lead[0]} leader={NAMES[lead[2]['leader']]} "
              f"standby={NAMES[lead[2]['standby']]}")
        for k in range(3):
            s = active_cell(data, C["DISK_CELL_LBA"] + 2 * k, "so_slot_cell")
            print(f"slots {NAMES[k]}", None if not s else
                  f"cell={s[1]} seq={s[0]} active={s[2]['active']} generations={s[2]['generation']} "
                  f"probation={s[2]['probation']} rollback={s[2]['rollback']}")
        return 0
    if cmd == "corrupt":
        i = int(argv[2])
        with open(disk, "r+b") as f:
            pos = C["DISK_LINEAGE_LBA"] * SECTOR + i * REC + 300
            f.seek(pos)
            b = f.read(1)
            f.seek(pos)
            f.write(bytes([b[0] ^ 0x5A]))
        return 0
    sys.exit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
