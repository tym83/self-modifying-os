#!/usr/bin/env python3
"""Checks of milestone 0b (docs/briefs/m0b-relations.md): the relations kernel
in partition 3 of the milestone-1 machine.

  M0B_ONLY=join python3 tests/m0b.py

Scenarios:

  join   the kernel builds its page tables, brings up both processors,
         announces its boot to time and graph, hears both and is heard by
         both for thirty seconds, maps only what the partition table grants
         it (read over QMP), and prints no FAULT, STOP, WEDGE, CORRUPT or
         SILENT line (the join test of Amae's tests/kernel/join.py, on this
         repository's machine).

  restart  a relations generation started by the leader boots (the lead
           fixture until graph starts relations generation 2).

  speed  the protocol module of milestone 1B (build/protocol.wasm) in the
         relations kernel's interpreter, without tasks: the time to load
         it, and the fuel and the time of each amae_step from the STEP
         lines, judged by the 1.25 s a step may take (Amae's
         docs/design/kernel.md 8.2). A heavy event runs in parts of
         bounded fuel, one STEP line each, so every line is judged.

Every verdict rests on the serial logs and on guest memory read over QMP.
"""
import os
import re
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "tools"))
import m0  # noqa: E402
import m1a  # noqa: E402

BUILD = m0.BUILD
THIRD = m0.THIRD
IMAGE = os.path.join(BUILD, f"{m0.THIRD_IMAGE}-g1.elf")


def S(name):
    """A constant or field offset of the spec by its C name, from the
    generated Lisp constants (tests/m0.py), which name every field."""
    return m0.C[name.lower().replace("_", "-")]


def field(data, struct_name, name, fmt, base=0):
    return struct.unpack_from("<" + fmt, data, base + S(f"SO_{struct_name}_{name}"))[0]


def symbol(image, name):
    out = subprocess.check_output(["nm", image], text=True)
    return int(next(l.split()[0] for l in out.splitlines() if l.split()[-1] == name), 16)


def page_tables(qmp, text):
    """ADR-K2 on live hardware: walk CR3 of kernel 2's processors and check
    every leaf against the partition table, which alone is trusted."""
    table = qmp.mem(S("PTABLE_ADDR"), S("SIZEOF_SO_PTABLE"))
    me = S("KERNEL_TABLE")
    p = S("SO_PTABLE_PARTS") + me * S("SIZEOF_SO_PARTITION")
    base, size = field(table, "PARTITION", "BASE", "Q", p), field(table, "PARTITION", "SIZE", "Q", p)
    ncpus = field(table, "PARTITION", "NCPUS", "B", p)
    apics = table[p + S("SO_PARTITION_APIC_IDS"):p + S("SO_PARTITION_APIC_IDS") + ncpus]
    lapic = field(table, "PTABLE", "LAPIC_BASE", "Q")
    regions = []
    for i in range(field(table, "PTABLE", "NREGION", "B")):
        r = S("SO_PTABLE_REGIONS") + i * S("SIZEOF_SO_REGION")
        regions.append((field(table, "REGION", "BASE", "Q", r), field(table, "REGION", "SIZE", "Q", r),
                        field(table, "REGION", "WRITER", "B", r), field(table, "REGION", "READERS", "B", r)))
    registers = qmp.cmd("human-monitor-command", **{"command-line": "info registers -a"})
    roots = {}
    for block in re.split(r"\nCPU#", "\n" + registers)[1:]:
        cpu = int(block.split("\n", 1)[0])
        roots[cpu] = int(re.search(r"CR3=([0-9a-f]+)", block).group(1), 16) & ~4095
    cache = {}

    def entries(address):
        if address not in cache:
            cache[address] = struct.unpack("<512Q", qmp.mem(address, 4096))
        return cache[address]

    def walk(address, level):
        for entry in entries(address):
            if not entry & 1:
                continue
            physical = entry & 0x000FFFFFFFFFF000
            if level == 1 or (level in (2, 3) and entry & 128):
                length = 1 << (12 + (level - 1) * 9)
                yield physical & ~(length - 1), length, entry
            else:
                if entry & 4:
                    raise AssertionError(f"table entry {entry:x} open to user mode")
                yield from walk(physical, level - 1)

    leaves = 0
    for cpu in apics:
        if not base <= roots[cpu] < base + size:
            raise AssertionError(f"CPU{cpu}: CR3 {roots[cpu]:x} is not in the relations partition")
        for physical, length, entry in walk(roots[cpu], 4):
            leaves += 1
            writable, code = bool(entry & 2), not entry >> 63
            if physical <= lapic < physical + length:
                raise AssertionError(f"CPU{cpu}: the local APIC page {lapic:x} is mapped")
            if code and not (text[0] <= physical and physical + length <= text[1]):
                raise AssertionError(f"CPU{cpu}: {physical:x}+{length:x} is executable outside the image text")
            if code and writable:
                raise AssertionError(f"CPU{cpu}: {physical:x} is writable and executable")
            if base <= physical and physical + length <= base + size:
                continue
            region = next((r for r in regions if r[0] <= physical and physical + length <= r[0] + r[1]), None)
            if region is None:
                raise AssertionError(f"CPU{cpu}: foreign mapping {physical:x}+{length:x}")
            writer = region[2] in (me, S("KERNEL_ALL"))
            if writable and not writer or not (writer or region[3] >> me & 1):
                raise AssertionError(f"CPU{cpu}: {physical:x}+{length:x} writable={writable}, region={region}")
    return (f"{leaves} leaf mappings on {len(apics)} processors: own partition and granted regions only, "
            f"no APIC page {lapic:x}, code only in {text[0]:x}-{text[1]:x}")


def line(found):
    return found[1].string if found and found[1] else None


def scenario_join():
    m = m1a.Machine("m0b-join", "idle", service=False).start()
    try:
        t0 = time.monotonic()
        paging = line(m.com[3].wait(r"^PAGING kernel=relations", 600))
        boot = line(m.com[3].wait(r"^BOOT kernel=relations gen=1 ", 60))
        cpu1 = line(m.com[3].wait(r"^CPU kernel=relations cpu=1 ", 120))
        m0.report("join 1 page tables, boot line and two processors", bool(paging and boot and cpu1),
                  f"{paging} | {boot} | {cpu1}")
        peer_t = line(m.com[1].wait(rf"^PEER kernel=time peer={THIRD} gen=1 booted", 300))
        peer_g = line(m.com[2].wait(rf"^PEER kernel=graph peer={THIRD} gen=1 booted", 300))
        m0.report("join 2 time and graph read the boot letter", bool(peer_t and peer_g), f"{peer_t} | {peer_g}")
        hb_t = line(m.com[1].wait(rf"^HB kernel=time .*hears=time,graph,{THIRD}", 300))
        hb_g = line(m.com[2].wait(rf"^HB kernel=graph .*hears=time,graph,{THIRD}", 300))
        i_r, hb_r = m.com[3].wait(r"^HB kernel=relations t=(\d+) .*hears=time,graph,relations", 300)
        m0.report("join 3 the three hear each other", bool(hb_t and hb_g and hb_r),
                  f"{hb_t} | {hb_g} | {hb_r and hb_r.string}")
        steady = None
        if hb_r:
            t = int(hb_r.group(1))
            steady = line(m.com[3].wait(rf"^HB kernel=relations t={t + 30} .*hears=time,graph,relations", 120, i_r))
        start = len(m.com[1].items)
        later = line(m.com[1].wait(rf"^HB kernel=time .*hears=time,graph,{THIRD}", 30, start))
        beats = [l for l in m.com[3].lines()[i_r or 0:] if l.startswith("HB kernel=relations ")]
        m0.report("join 4 thirty seconds of mutual hearing", bool(steady and later),
                  f"{steady}; {later}; {len(beats)} HB lines on COM3")
        stat = [l for l in m.com[3].lines() if l.startswith("STAT kernel=relations ")]
        m0.report("join 5 letters counted both ways", bool(stat) and m0.stat_value(stat[-1], "recv_time")
                  and m0.stat_value(stat[-1], "sent_time") and m0.stat_value(stat[-1], "recv_graph"),
                  stat[-1] if stat else "no STAT line")
        text = (symbol(IMAGE, "kl_text_start"), symbol(IMAGE, "kl_text_end"))
        try:
            m0.report("join 6 page tables (ADR-K2)", True, page_tables(m.qmp, text))
        except AssertionError as e:
            m0.report("join 6 page tables (ADR-K2)", False, str(e))
        says = [line(m.com[k].wait(rf"^PROTOCOL kernel={n} says STEP fixture=", 120)) for k, n in
                ((1, "time"), (2, "graph"), (3, "relations"))]
        started = line(m.com[3].wait(r"^PROTOCOL kernel=relations start rc=0 bytes=\d+", 60))
        m0.report("join 8 the protocol module starts in all three kernels", all(says) and bool(started),
                  " | ".join(str(x) for x in says + [started]))
        bad = [l for l in m.com[3].lines() if re.match(r"^(FAULT|STOP|WEDGE|CORRUPT|SILENT|amae:) ", l)
               or l.startswith("amae: ") or l.startswith("PROTOCOL kernel=relations error")]
        m0.report("join 7 no fault on COM3", not bad,
                  "; ".join(bad[:3]) or f"{len(m.com[3].lines())} lines in {time.monotonic() - t0:.0f} s")
    finally:
        m.stop()


def scenario_restart():
    """A relations generation started by the leader: the lead fixture until
    graph, the new leader, starts relations generation 2; the new kernel must
    print its BOOT line. On a STOP line the table, the boot record, the
    identity map and the processors are read over QMP for the log."""
    m = m1a.Machine("m0b-restart", "lead").start()
    try:
        m.com[1].wait(r"^HB kernel=time .*hears=time,graph,relations", 400)
        time.sleep(5)
        # generation 2 can boot only after the halt, and it boots a second or
        # two after graph prints its SLOT line, often before this test reads
        # that line: COM3 is searched from the halt on
        n = len(m.com[3].items)
        m.send(1, "halt\r")
        _, slot = m.com[2].wait(r"^SLOT kernel=graph start subject=relations slot=\d gen=2 rc=\d+", 2400)
        i, seen = m.com[3].wait(r"^(BOOT kernel=relations gen=2 .*|STOP kernel=relations .*)", 120, n)
        detail = f"{line((0, slot))} | {seen and seen.group(0)}"
        if seen and seen.group(0).startswith("STOP"):
            pt = m.qmp.mem(0x30000000, 0x6000)
            q = lambda o: struct.unpack_from("<Q", pt, o)[0]  # noqa: E731
            regs = str(m.qmp.cmd("human-monitor-command", **{"command-line": "info registers -a"}))
            cpus = []
            for blk in regs.split("CPU#")[6:8]:
                rip, rdi = re.search(r"RIP=(\w+)", blk), re.search(r"RDI=(\w+)", blk)
                cpus.append(f"cpu{blk.split()[0]} rip={rip and rip.group(1)} rdi={rdi and rdi.group(1)}")
            detail += (f" | table {m.qmp.mem(S('PTABLE_ADDR'), 16).hex()} | boot record "
                       f"{m.qmp.mem(0x30000000 + S('PART_BOOTINFO_OFFSET'), 40).hex()} | identity map "
                       f"pml4[0]={q(0):#x} pd1[128]={q(0x3000 + 128 * 8):#x} | " + "; ".join(cpus))
        m0.report("restart a relations generation started by the leader boots",
                  bool(seen and seen.group(0).startswith("BOOT")), detail)
    finally:
        m.stop()


def scenario_speed(minutes=int(os.environ.get("M0B_SPEED_MINUTES", "40"))):
    import m1b
    m = m1b.Machine("m0b-speed", []).start()
    try:
        loaded = line(m.com[3].wait(r"^PROTOCOL kernel=relations loaded bytes=\d+ in \d+ s", 1800))
        started = line(m.com[3].wait(r"^PROTOCOL kernel=relations start rc=0", 1800))
        m0.report("speed 1 the protocol module loads and starts", bool(loaded and started), f"{loaded} | {started}")
        end = time.monotonic() + minutes * 60
        while time.monotonic() < end:
            time.sleep(30)
        steps = [re.match(r"^STEP kernel=relations n=(\d+) event=(\d+) fuel=(\d+) ms=(\d+)", l)
                 for l in m.com[3].lines()]
        steps = [(int(x.group(2)), int(x.group(3)), int(x.group(4))) for x in steps if x]
        later = steps[1:]  # the start event is its own case
        fuel = sorted(f for _, f, _ in later)
        ms = sorted(t for _, _, t in later)
        rate = sum(fuel) / max(1, sum(ms)) * 1000
        med = lambda v: v[len(v) // 2] if v else None  # noqa: E731
        # an event heavier than one step's fuel runs in parts, one STEP line each;
        # the line of its last part carries the whole event's fuel and time
        events = [re.search(r" done=1 event_fuel=(\d+) event_ms=(\d+)", l) for l in m.com[3].lines()
                  if l.startswith("STEP kernel=relations ")]
        events = [(int(x.group(1)), int(x.group(2))) for x in events if x][1:]
        heaviest = max(events, default=None)
        graph = [l for l in m.com[2].lines() if l.startswith("PROTOCOL kernel=graph says")]
        relations = [l for l in m.com[3].lines() if l.startswith("PROTOCOL kernel=relations says")]
        detail = (f"{len(steps)} steps in {minutes} min; start event fuel={steps[0][1] if steps else None} "
                  f"ms={steps[0][2] if steps else None}; later steps: median fuel={med(fuel)} max={fuel[-1:]} "
                  f"median ms={med(ms)} max={ms[-1:]}; {len(events)} later events, the heaviest fuel={heaviest and heaviest[0]} "
                  f"ms={heaviest and heaviest[1]} in {len(later)} parts in all; {rate:.0f} wasm instructions/s through the host; "
                  f"protocol lines: graph {len(graph)}, relations {len(relations)}")
        m0.report("speed 2 every amae_step within 1.25 s", bool(later) and ms[-1] <= 1250, detail)
    finally:
        m.stop()


def main():
    only = [x for x in os.environ.get("M0B_ONLY", "").split(",") if x]
    os.makedirs(os.path.join(BUILD, "m1a-run"), exist_ok=True)
    for name, fn in (("join", scenario_join), ("restart", scenario_restart),
                     ("speed", scenario_speed)):
        if not only or name in only:
            try:
                fn()
            except Exception as e:  # a scenario that breaks is a failed check, and the others still run
                m0.report(f"{name} scenario", False, f"raised {e!r}")
    good = sum(1 for _, ok in m0.results if ok)
    print(f"m0b: {good}/{len(m0.results)} checks passed", flush=True)
    return 0 if m0.results and good == len(m0.results) else 1


if __name__ == "__main__":
    sys.exit(main())
