#!/usr/bin/env python3
"""Acceptance test of milestone 0 (docs/briefs/m0.md), run by tests/m0.sh.

The guest is one QEMU x86-64 machine (6 CPUs, 2 GiB, TCG). Every check reads
evidence from outside the guest: the serial log files that QEMU writes for
each COM port, the CPU state that QEMU reports over QMP (`info registers -a`)
and guest memory read with QMP `pmemsave`. The guest's own claims are only
trusted where an outside oracle backs them.
"""
import json
import os
import re
import socket
import struct
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
# SELFOS_ACCEL=kvm runs the guests with hardware acceleration on a stand that
# has /dev/kvm; the default is the emulator. Under KVM the guest CPU is the
# host's without SVM and VMX: the machine must not offer virtualisation to
# the kernels (design, roots of trust), as with VT-x disabled in the BIOS.
ACCEL = os.environ.get("SELFOS_ACCEL", "tcg")


def accel_args(cpu=None):
    """QEMU arguments for the accelerator and the guest CPU."""
    if ACCEL == "kvm":
        return ["-accel", "kvm", "-cpu", "host,-svm,-vmx"]
    if ACCEL != "tcg":
        raise SystemExit(f"SELFOS_ACCEL={ACCEL}: use tcg or kvm")
    return ["-accel", "tcg"] + (["-cpu", cpu] if cpu else [])
RUN = os.path.join(BUILD, "m0-run")
# The kernel in partition 3, as the Makefile's THIRD names it: the relations
# kernel (milestone 0b) or the interim graph-b. Every test names it through
# THIRD, in the log lines of all three kernels, and loads THIRD_IMAGE.
THIRD = "graph-b" if os.environ.get("THIRD", "relations") in ("graph-b", "graphb") else "relations"
THIRD_IMAGE = "graphb" if THIRD == "graph-b" else "relations"

TIME_RANGE = (0x01000000, 0x10000000)
GRAPH_RANGE = (0x10000000, 0x30000000)
GRAPH_IMAGE_BASE = 0x10100000
STATUS_BASE = 0x50001000
TIME_CPUS, GRAPH_CPUS, TABLE_CPUS = (0, 1), (2, 3), (4, 5)
HB_WINDOW = 30

results = []


def lisp_constants():
    consts = {}
    for line in open(os.path.join(ROOT, "shared", "gen", "selfos.lisp")):
        m = re.match(r"\(defconstant \+([a-z0-9-]+)\+ (#x[0-9A-F]+|\d+)\)", line)
        if m:
            v = m.group(2)
            consts[m.group(1)] = int(v[2:], 16) if v.startswith("#x") else int(v)
    return consts


C = lisp_constants()


def report(name, ok, detail):
    line = f"{'PASS' if ok else 'FAIL'} {name}: {detail}"
    print(line, flush=True)
    results.append((name, ok))
    return ok


def log(msg):
    print(f"  [{time.strftime('%H:%M:%S')}] {msg}", flush=True)


class Serial:
    """A COM port: QEMU writes everything the guest sends to LOG; the socket
    is kept connected only to type commands into the guest."""

    def __init__(self, n):
        self.path = os.path.join(RUN, f"com{n}.log")
        self.sock_path = os.path.join(RUN, f"com{n}.sock")
        self.sock = None

    def connect(self):
        for _ in range(100):
            try:
                s = socket.socket(socket.AF_UNIX)
                s.connect(self.sock_path)
                self.sock = s
                threading.Thread(target=self._drain, daemon=True).start()
                return
            except OSError:
                time.sleep(0.1)
        raise RuntimeError(f"cannot connect to {self.sock_path}")

    def _drain(self):
        try:
            while self.sock.recv(4096):
                pass
        except OSError:
            pass

    def send(self, text):
        for ch in text:  # the UART has a 16-byte FIFO: type slowly
            self.sock.sendall(ch.encode())
            time.sleep(0.02)

    def lines(self):
        try:
            with open(self.path, "rb") as f:
                data = f.read().decode(errors="replace")
        except FileNotFoundError:
            return []
        return [l.rstrip("\r") for l in data.split("\n")[:-1]]

    def wait(self, pattern, timeout, start=0):
        """First line matching PATTERN at index >= START; returns (index, match)."""
        rx = re.compile(pattern)
        end = time.time() + timeout
        while time.time() < end:
            ls = self.lines()
            for i in range(start, len(ls)):
                m = rx.search(ls[i])
                if m:
                    return i, m
            time.sleep(0.2)
        return None, None

    def count(self):
        return len(self.lines())


class Qmp:
    def __init__(self, path):
        self.path = path

    def connect(self):
        for _ in range(100):
            try:
                self.s = socket.socket(socket.AF_UNIX)
                self.s.connect(self.path)
                break
            except OSError:
                time.sleep(0.1)
        self.f = self.s.makefile("rw")
        json.loads(self.f.readline())
        self.cmd("qmp_capabilities")

    def cmd(self, name, **args):
        self.f.write(json.dumps({"execute": name, "arguments": args}) + "\n")
        self.f.flush()
        while True:
            r = json.loads(self.f.readline())
            if "return" in r:
                return r["return"]
            if "error" in r:
                raise RuntimeError(f"QMP {name}: {r['error']}")

    def cpus(self):
        """CPU state per CPU index: rip, halted, cr0, rflags, efer."""
        text = self.cmd("human-monitor-command", **{"command-line": "info registers -a"})
        out = {}
        for block in re.split(r"\nCPU#", "\n" + text)[1:]:
            idx = int(block.split("\n", 1)[0])
            rip = re.search(r"(?:RIP|EIP)=([0-9a-f]+)", block)
            out[idx] = {
                "rip": int(rip.group(1), 16),
                "halted": "HLT=1" in block,
                "cr0": int(re.search(r"CR0=([0-9a-f]+)", block).group(1), 16),
                "rflags": int(re.search(r"(?:RFL|EFL)=([0-9a-f]+)", block).group(1), 16),
                "efer": int(re.search(r"EFER=([0-9a-f]+)", block).group(1), 16) if "EFER=" in block else 0,
            }
        return out

    def mem(self, addr, size):
        path = os.path.join(RUN, f"mem-{addr:x}-{size:x}.bin")
        self.cmd("pmemsave", val=addr, size=size, filename=path)
        with open(path, "rb") as f:
            return f.read()


def elf_load_bytes(path):
    """Bytes and address of the single PT_LOAD segment of a kernel ELF."""
    data = open(path, "rb").read()
    phoff, = struct.unpack_from("<Q", data, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    for i in range(phnum):
        typ, flags, off, vaddr, paddr, filesz, memsz = struct.unpack_from("<IIQQQQQ", data, phoff + i * phentsize)
        if typ == 1:
            return paddr, data[off:off + filesz]
    raise ValueError(f"{path}: no PT_LOAD")


def in_range(v, r):
    return r[0] <= v < r[1]


def hb_ok(line, who):
    m = re.search(r"hears=(\S+)", line)
    return m is not None and set(m.group(1).split(",")) >= {"time", "graph"}


def stat_value(line, key):
    m = re.search(rf"\b{key}=(\d+)", line)
    return int(m.group(1)) if m else None


def main():
    os.makedirs(RUN, exist_ok=True)
    for f in os.listdir(RUN):
        os.unlink(os.path.join(RUN, f))
    com = {n: Serial(n) for n in (1, 2, 3)}
    qmp = Qmp(os.path.join(RUN, "qmp.sock"))
    args = ["nice", "qemu-system-x86_64", "-machine", "pc", "-m", "2G", "-smp", "6", *accel_args(),
            "-display", "none", "-no-reboot", "-no-shutdown", "-cdrom", os.path.join(BUILD, "selfos.iso"),
            "-qmp", f"unix:{qmp.path},server=on,wait=off"]
    for n in (1, 2, 3):
        args += ["-chardev", f"socket,id=com{n},path={com[n].sock_path},server=on,wait=off,logfile={com[n].path}",
                 "-serial", f"chardev:com{n}"]
    qemu = subprocess.Popen(args, stdout=open(os.path.join(RUN, "qemu.out"), "w"), stderr=subprocess.STDOUT)
    try:
        for n in (1, 2, 3):
            com[n].connect()
        qmp.connect()
        run_checks(com, qmp)
    finally:
        try:
            qmp.cmd("quit")
        except Exception:
            pass
        try:
            qemu.wait(10)
        except subprocess.TimeoutExpired:
            qemu.kill()
    passed = sum(1 for _, ok in results if ok)
    print(f"m0: {passed}/{len(results)} checks passed", flush=True)
    return 0 if results and passed == len(results) else 1


def run_checks(com, qmp):
    c1, c2, c3 = com[1], com[2], com[3]

    # ---- 1. boot records on own COM ports, CPU sets confirmed by QEMU ----
    _, bt = c1.wait(r"^BOOT kernel=time gen=1 cpus=(\S+) .*reason=cold", 90)
    _, bg = c2.wait(r"^BOOT kernel=graph gen=1 cpus=(\S+) .*lang=lisp", 90)
    _, be = c1.wait(r"^EMPTY kernel=table cpus=(\S+)", 10)
    time.sleep(2)
    cpus = qmp.cpus()
    on = lambda idxs, rng: all(cpus[i]["cr0"] & 0x80000000 and in_range(cpus[i]["rip"], rng) for i in idxs)
    idle = all(not (cpus[i]["cr0"] & 0x80000000) for i in TABLE_CPUS)
    report("1 boot records", bool(bt and bg and be) and bt.group(1) == "0,1" and bg.group(1) == "2,3"
           and be.group(1) == "4,5" and on(TIME_CPUS, TIME_RANGE) and on(GRAPH_CPUS, GRAPH_RANGE) and idle,
           f"COM1 time cpus={bt and bt.group(1)}, COM2 graph cpus={bg and bg.group(1)}, table reserved "
           f"cpus={be and be.group(1)}; QMP RIP: " + " ".join(f"cpu{i}={cpus[i]['rip']:#x}" for i in sorted(cpus))
           + f"; table CPUs outside paging: {idle}")

    # ---- 2. 1000 letters each way, full ring, corruption detected and reset ----
    _, lt = c1.wait(r"^LETTERS from=graph to=time data=(\d+) bad=(\d+) corrupt=(\d+)", 120)
    _, lg = c2.wait(r"^LETTERS from=time to=graph data=(\d+) bad=(\d+) corrupt=(\d+)", 120)
    _, st = c1.wait(r"^SENT from=time to=graph data=(\d+) full_waits=(\d+)", 60)
    _, sg = c2.wait(r"^SENT from=graph to=time data=(\d+) full_waits=(\d+)", 60)
    good = lambda m: m is not None and m.group(1) == "1000" and m.group(2) == "0" and m.group(3) == "0"
    full = st is not None and sg is not None and int(st.group(2)) > 0 and int(sg.group(2)) > 0
    report("2a 1000 letters each way", good(lt) and good(lg) and st is not None and sg is not None
           and st.group(1) == "1000" and sg.group(1) == "1000",
           f"time received {lt and lt.group(0)}; graph received {lg and lg.group(0)}")
    report("2b full ring met and resumed", full,
           f"time->graph full_waits={st and st.group(2)}, graph->time full_waits={sg and sg.group(2)}")

    # ---- 3. heartbeat: 30 s of mutual hearing on both kernels ----
    i1, h1 = c1.wait(r"^HB kernel=time t=(\d+) .*hears=time,graph", 60)
    i2, h2 = c2.wait(r"^HB kernel=graph t=(\d+) .*hears=time,graph", 60)
    ok3 = h1 is not None and h2 is not None
    detail3 = "no mutual heartbeat"
    if ok3:
        t1, t2 = int(h1.group(1)), int(h2.group(1))
        c1.wait(rf"^HB kernel=time t={t1 + HB_WINDOW} ", HB_WINDOW + 30, i1)
        c2.wait(rf"^HB kernel=graph t={t2 + HB_WINDOW} ", HB_WINDOW + 30, i2)
        hb1 = [l for l in c1.lines()[i1:] if l.startswith("HB kernel=time")][:HB_WINDOW + 1]
        hb2 = [l for l in c2.lines()[i2:] if l.startswith("HB kernel=graph")][:HB_WINDOW + 1]
        ok3 = len(hb1) == HB_WINDOW + 1 and len(hb2) == HB_WINDOW + 1 \
            and all(hb_ok(l, "time") for l in hb1) and all(hb_ok(l, "graph") for l in hb2)
        detail3 = (f"time beats t={t1}..{t1 + HB_WINDOW} ({len(hb1)} lines, all hear graph: "
                   f"{all(hb_ok(l, 'time') for l in hb1)}); graph beats t={t2}..{t2 + HB_WINDOW} "
                   f"({len(hb2)} lines, all hear time: {all(hb_ok(l, 'graph') for l in hb2)})")
    report("3 heartbeat 30 s mutual", ok3, detail3)

    # ---- 2c. corruption: random bytes written into the graph->time ring ----
    n1, n2 = c1.count(), c2.count()
    c2.send("corrupt time\r")
    _, scr = c2.wait(r"^SCRIBBLE kernel=graph ring=graph->time bytes=256", 20, n2)
    _, cor = c1.wait(r"^CORRUPT kernel=time ring=graph->time reason=(\d+) epoch=(\d+)", 20, n1)
    _, rep = c2.wait(r"^REPORT kernel=graph from=time ring=graph->time reason=(\d+) epoch=(\d+)", 20, n2)
    _, rst = c2.wait(r"^RESET kernel=graph ring=graph->time epoch=(\d+)", 20, n2)
    ir, rsy = c1.wait(r"^RESYNC kernel=time ring=graph->time epoch=(\d+)", 20, n1)
    resumed = None
    if ir is not None:
        _, s_before = c1.wait(r"^STAT kernel=time .*recv_graph=(\d+)", 10, ir)
        if s_before:
            want = int(s_before.group(1)) + 20
            end = time.time() + 30
            while time.time() < end and resumed is None:
                for l in c1.lines()[ir:]:
                    v = stat_value(l, "recv_graph") if l.startswith("STAT kernel=time") else None
                    if v is not None and v >= want:
                        resumed = v
                time.sleep(0.5)
    bad_after = [l for l in c1.lines()[n1:] if re.match(r"^LETTERS .* bad=[1-9]", l)]
    report("2c corruption detected, reported, reset, traffic resumes",
           bool(scr and cor and rep and rst and rsy) and resumed is not None and not bad_after
           and int(rsy.group(1)) == int(rst.group(1)),
           f"{cor and cor.group(0)} | {rep and rep.group(0)} | {rst and rst.group(0)} | "
           f"{rsy and rsy.group(0)} | recv_graph after resync reached {resumed}")

    # ---- 4. time restarts graph from its second image ----
    n1, n2 = c1.count(), c2.count()
    seq_before = None
    for l in reversed(c1.lines()):
        if l.startswith("STAT kernel=time"):
            seq_before = stat_value(l, "seq_graph")
            break
    c1.send("restart graph 2\r")
    _, rs = c1.wait(r"^RESTART kernel=graph gen=2 rc=(\d+)", 30, n1)
    ib2, b2 = c2.wait(r"^BOOT kernel=graph gen=2 cpus=(\S+) .*reason=leader", 60, n2)
    _, res = c2.wait(r"^RESUME kernel=graph ring=time->graph last_seq=(\d+) epoch=(\d+)", 10, n2)
    _, peer = c1.wait(r"^PEER kernel=time peer=graph gen=2 booted", 30, n1)
    time.sleep(1)
    addr, g2 = elf_load_bytes(os.path.join(BUILD, "graph-g2.elf"))
    _, g1 = elf_load_bytes(os.path.join(BUILD, "graph-g1.elf"))
    mem = qmp.mem(addr, len(g2))
    # the one word the kernel writes inside its own image (release.word)
    cell = None
    for l in open(os.path.join(BUILD, "graph-g2.elf.map")):
        a, name = l.split()[:2]
        if name == "RELEASE-CELL":
            cell = (int(a, 16) + 7) & ~7
    diff = [GRAPH_IMAGE_BASE + i for i in range(len(g2)) if mem[i:i + 1] != g2[i:i + 1]] if len(mem) == len(g2) else None
    image_ok = addr == GRAPH_IMAGE_BASE and g1 != g2 and diff is not None and cell is not None \
        and all(cell <= d < cell + 8 for d in diff)
    # letters continue without a gap in both directions
    ib, hb = c2.wait(r"^HB kernel=graph t=\d+ .*hears=time,graph", 30, ib2 or n2)
    time.sleep(5)
    gaps = [l for l in c1.lines()[n1:] + c2.lines()[n2:] if re.match(r"^(LOST|CORRUPT|RESYNC) ", l)]
    seq_after = None
    for l in reversed(c1.lines()):
        if l.startswith("STAT kernel=time"):
            seq_after = stat_value(l, "seq_graph")
            break
    # count only what generation 2 printed: a STAT from generation 1 can land between n2 and the restart
    g2_stats = [l for l in c2.lines()[(ib2 if ib2 is not None else n2):] if l.startswith("STAT kernel=graph")]
    recv = [stat_value(l, "recv_time") for l in g2_stats]
    report("4 restart graph from second image",
           bool(rs and b2 and res and peer) and rs.group(1) == "2" and b2.group(1) == "2,3" and image_ok
           and not gaps and seq_before is not None and seq_after is not None and seq_after > seq_before
           and len(recv) >= 2 and recv[-1] > recv[0] and hb is not None,
           f"{b2 and b2.group(0)} | {res and res.group(0)} | graph partition bytes at {addr:#x} equal "
           f"graph-g2.elf ({len(g2)} bytes) except the release word: {image_ok} | time seq_graph {seq_before} -> {seq_after}, "
           f"graph recv_time {recv[:1]} -> {recv[-1:]} | gap lines: {gaps}")

    # ---- 5 and 6. time halts; graph takes over and restarts it; replay ----
    n1, n2 = c1.count(), c2.count()
    c1.send("halt\r")
    _, ht = c1.wait(r"^HALT kernel=time index=(\d+) hash=([0-9a-f]{64})", 20, n1)
    time.sleep(1.5)
    cpus = qmp.cpus()
    halted = all(cpus[i]["halted"] and not (cpus[i]["rflags"] & 0x200) and in_range(cpus[i]["rip"], TIME_RANGE)
                 for i in TIME_CPUS)
    status = qmp.mem(STATUS_BASE + C["kernel-time"] * 0x1000, C["sizeof-so-status"])
    pub_index, = struct.unpack_from("<Q", status, C["so-status-published-index"])
    pub_hash = status[C["so-status-published-hash"]:C["so-status-published-hash"] + 32].hex()
    _, sil = c2.wait(r"^SILENT kernel=graph peer=time .*confirmation=(\S+)", 30, n2)
    _, tk = c2.wait(r"^TAKEOVER kernel=graph peer=time gen=1 start rc=(\d+) leader=graph successor=time", 30, n2)
    ibt, bt2 = c1.wait(r"^BOOT kernel=time gen=1 cpus=(\S+) .*reason=restart-by-successor starter=(\d+)", 60, n1)
    _, rp = c1.wait(r"^REPLAY kernel=time entries=(\d+) journal=(\d+) published=([0-9a-f]{64}) "
                    r"replayed=([0-9a-f]{64}) match=(\w+)", 120, n1)
    time.sleep(2)
    cpus2 = qmp.cpus()
    running = all(cpus2[i]["cr0"] & 0x80000000 and in_range(cpus2[i]["rip"], TIME_RANGE) for i in TIME_CPUS)
    report("5 successor detects silence and restarts time",
           bool(ht and sil and tk and bt2) and halted and tk.group(1) == "2" and bt2.group(1) == "0,1"
           and bt2.group(2) == str(C["kernel-graph"]) and running,
           f"QMP after halt: " + " ".join(f"cpu{i} HLT={cpus[i]['halted']} IF={(cpus[i]['rflags'] >> 9) & 1} "
                                           f"rip={cpus[i]['rip']:#x}" for i in TIME_CPUS)
           + f" | {sil and sil.group(0)} | {tk and tk.group(0)} | {bt2 and bt2.group(0)}")
    report("6 time replays its journal to the published state hash",
           bool(ht and rp) and rp.group(5) == "yes" and rp.group(3) == rp.group(4) == ht.group(2) == pub_hash
           and int(ht.group(1)) == pub_index == int(rp.group(1)),
           f"HALT hash={ht and ht.group(2)} index={ht and ht.group(1)}; status page in memory: "
           f"index={pub_index} hash={pub_hash}; {rp and rp.group(0)}")
    # after the takeover both kernels hear each other again
    _, hba = c1.wait(r"^HB kernel=time t=\d+ .*hears=time,graph", 60, ibt or n1)
    report("5b both kernels hear each other after the takeover", hba is not None, hba.group(0) if hba else "no")

    # ---- 7. invariant 2 on the images, and on planted bad objects ----
    imgs = [os.path.join(BUILD, f) for f in ("time.elf", "graph-g1.elf", "graph-g2.elf")]
    r = subprocess.run([os.path.join(ROOT, "tools", "check-inv2.sh")] + imgs, capture_output=True, text=True)
    bads = sorted(f for f in os.listdir(os.path.join(BUILD, "inv2")) if f.endswith(".elf"))
    caught = []
    for b in bads:
        rb = subprocess.run([os.path.join(ROOT, "tools", "check-inv2.sh"), os.path.join(BUILD, "inv2", b)],
                            capture_output=True, text=True)
        caught.append((b, rb.returncode != 0, rb.stdout.strip().splitlines()[1:2]))
    report("7 invariant 2", r.returncode == 0 and bads and all(c for _, c, _ in caught),
           " ".join(r.stdout.split("\n")).strip() + " | planted: "
           + "; ".join(f"{b} rejected={c} {w[0].strip() if w else ''}" for b, c, w in caught))


if __name__ == "__main__":
    sys.exit(main())
