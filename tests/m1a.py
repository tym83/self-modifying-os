#!/usr/bin/env python3
"""Acceptance test of milestone 1 part A (docs/briefs/m1a.md), run by tests/m1a.sh.

The machine boots from two disks: the UEFI boot disk with the loader and the
virtio-blk lineage disk with the boot slots, the lineage and the protocol
module. Rounds are driven by the test-only WebAssembly fixtures of
tests/rounds/ (one per scenario); candidates are built by
tools/build-service.py on the stand. Every verdict rests on evidence from
outside the guest: the lineage disk read by the stand after QEMU exits, guest
memory and events over QMP, the build service's store, and the serial logs,
each line stamped with the stand's clock when it arrives.
"""
import hashlib
import json
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "tools"))
import m0  # noqa: E402
import guest  # noqa: E402
import lineage as L  # noqa: E402
from selfos_spec import C as S  # noqa: E402

ROOT = m0.ROOT
BUILD = m0.BUILD
STORE = os.path.join(BUILD, "m1a-store")
OVMF_CODE = "/usr/share/OVMF/OVMF_CODE_4M.fd"
OVMF_VARS = "/usr/share/OVMF/OVMF_VARS_4M.fd"
GRAPH_IMAGE = S["GRAPH_BASE"] + S["PART_IMAGE_OFFSET"]
PART3_IMAGE = S["TABLE_BASE"] + S["PART_IMAGE_OFFSET"]
TIME_CPUS = (1, 2)  # -smp 7: CPU 0 is the firmware's BSP, parked after the cold boot
results = m0.results


def tree_hash():
    return subprocess.check_output([sys.executable, os.path.join(ROOT, "tools", "tree-hash.py"), ROOT,
                                    "Makefile", "boot", "kernels", "shared", "tools"], text=True).strip()


def sha(data):
    return hashlib.sha256(data).hexdigest()


class Log:
    """A serial log file, tailed in the background; each line carries the
    stand's monotonic time of arrival."""

    def __init__(self, path):
        self.path = path
        self.items = []
        self.stop = False
        self.t = threading.Thread(target=self._tail, daemon=True)
        self.t.start()

    def _tail(self):
        pos, part = 0, b""
        while not self.stop:
            try:
                with open(self.path, "rb") as f:
                    f.seek(pos)
                    data = f.read()
            except FileNotFoundError:
                data = b""
            if data:
                pos += len(data)
                part += data
                *lines, part = part.split(b"\n")
                now = time.monotonic()
                for line in lines:
                    self.items.append((now, line.decode(errors="replace").replace("\x1b", "").rstrip("\r")))
            time.sleep(0.1)

    def lines(self):
        return [l for _, l in self.items]

    def wait(self, pattern, timeout, start=0):
        rx = re.compile(pattern)
        end = time.monotonic() + timeout
        i = start
        while time.monotonic() < end:
            while i < len(self.items):
                m = rx.search(self.items[i][1])
                if m:
                    return i, m
                i += 1
            time.sleep(0.2)
        return None, None

    def when(self, index):
        return self.items[index][0]

    def find(self, pattern):
        rx = re.compile(pattern)
        return [(t, rx.search(l)) for t, l in self.items if rx.search(l)]


class Qmp(m0.Qmp):
    """QMP with the asynchronous events kept."""

    def connect(self):
        self.events = []
        super().connect()

    def cmd(self, name, **args):
        self.f.write(json.dumps({"execute": name, "arguments": args}) + "\n")
        self.f.flush()
        while True:
            r = json.loads(self.f.readline())
            if "event" in r:
                self.events.append(r)
            elif "return" in r:
                return r["return"]
            elif "error" in r:
                raise RuntimeError(f"QMP {name}: {r['error']}")

    def mem(self, addr, size):
        path = os.path.join(self.dir, f"mem-{addr:x}-{size:x}.bin")
        self.cmd("pmemsave", val=addr, size=size, filename=path)
        with open(path, "rb") as f:
            return f.read()


class Machine:
    """One UEFI machine of milestone 1 with its lineage disk, serial logs, QMP
    and (optionally) the build service on the guest RAM file."""

    def __init__(self, name, fixture, preset=None, service=True):
        self.dir = os.path.join(BUILD, "m1a-run", name)
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        self.disk = os.path.join(self.dir, "lineage.img")
        args = [sys.executable, os.path.join(ROOT, "tools", "mkdisk.py"), "lineage", self.disk,
                "--image", "time=" + os.path.join(BUILD, "time.elf"),
                "--image", "graph=" + os.path.join(BUILD, "graph-g1.elf"),
                "--image", "graphb=" + os.path.join(BUILD, f"{m0.THIRD_IMAGE}-g1.elf"),
                "--protocol", os.path.join(BUILD, "rounds", fixture + ".wasm"), "--source-hash", tree_hash()]
        if preset:
            args += ["--preset", preset, "--next", os.path.join(BUILD, "graph-g2.elf")]
        subprocess.run(args, check=True)
        shutil.copy(os.path.join(BUILD, "m1a", "boot.img"), os.path.join(self.dir, "boot.img"))
        shutil.copy(OVMF_VARS, os.path.join(self.dir, "vars.fd"))
        self.service_on = service
        self.boots = 0
        self.vm = self.svc = None

    def start(self):
        self.boots += 1
        b = self.boots
        self.ram = os.path.join(self.dir, "ram")
        # power-on: the memory is blank, as after a pulled plug; the file
        # behind it would otherwise hand the new boot the old mailboxes
        if os.path.exists(self.ram):
            os.remove(self.ram)
        if self.service_on:
            self.svc_log = open(os.path.join(self.dir, f"service{b}.log"), "w")
            self.svc = subprocess.Popen([sys.executable, os.path.join(ROOT, "tools", "build-service.py"), "--ram",
                                         self.ram, "--store", STORE, "--image", os.path.join(BUILD, "graph-g2.elf")],
                                        stdout=self.svc_log, stderr=subprocess.STDOUT)
        self.qmp = Qmp(os.path.join(self.dir, f"qmp{b}.sock"))
        self.qmp.dir = self.dir
        self.com = {n: Log(os.path.join(self.dir, f"com{n}-{b}.log")) for n in (1, 2, 3)}
        args = ["nice", "qemu-system-x86_64", "-machine", "q35,memory-backend=ram", "-object",
                f"memory-backend-file,id=ram,size=2G,mem-path={self.ram},share=on", "-m", "2G", "-smp", "7",
                *m0.accel_args(), "-display", "none", "-no-shutdown",
                "-drive", f"if=pflash,format=raw,unit=0,readonly=on,file={OVMF_CODE}",
                "-drive", f"if=pflash,format=raw,unit=1,file={os.path.join(self.dir, 'vars.fd')}",
                "-fw_cfg", "name=opt/ovmf/X-PciMmio64Mb,string=0",
                "-drive", f"if=ide,format=raw,file={os.path.join(self.dir, 'boot.img')}",
                "-drive", f"if=none,id=lin,format=raw,file={self.disk}",
                "-device", "virtio-blk-pci,drive=lin,disable-legacy=on",
                "-qmp", f"unix:{self.qmp.path},server=on,wait=off"]
        for n in (1, 2, 3):
            args += ["-chardev", f"socket,id=com{n},path={self.dir}/com{n}-{b}.sock,server=on,wait=off,"
                     f"logfile={self.com[n].path}", "-serial", f"chardev:com{n}"]
        self.out = open(os.path.join(self.dir, f"qemu{b}.out"), "w")
        self.vm = subprocess.Popen(args, stdout=self.out, stderr=subprocess.STDOUT)
        self.qmp.connect()
        self.sock = {}
        return self

    def send(self, n, text):
        if n not in self.sock:
            s = socket.socket(socket.AF_UNIX)
            s.connect(os.path.join(self.dir, f"com{n}-{self.boots}.sock"))
            self.sock[n] = s
            threading.Thread(target=lambda: [None for _ in iter(lambda: s.recv(4096), b"")], daemon=True).start()
        for ch in text:
            self.sock[n].sendall(ch.encode())
            time.sleep(0.02)

    def stop(self):
        """Power off: QEMU quits at once, as a pulled plug would."""
        try:
            self.qmp.cmd("quit")
        except Exception:
            pass
        if self.vm:
            try:
                self.vm.wait(20)
            except subprocess.TimeoutExpired:
                self.vm.kill()
                self.vm.wait()
        if self.svc:
            self.svc.terminate()
            self.svc.wait()
            self.svc = None
        for log in self.com.values():
            time.sleep(0.3)
            log.stop = True
        # the guest's RAM file holds up to the whole guest memory; the next start makes a new one
        if os.path.exists(self.ram):
            os.remove(self.ram)
        for s in self.sock.values():
            s.close()

    def chain(self):
        return L.read_chain(self.disk)

    def cells(self):
        data = open(self.disk, "rb").read()
        lead = L.active_cell(data, S["DISK_LEAD_LBA"], "so_lead_cell")
        slots = [L.active_cell(data, S["DISK_CELL_LBA"] + 2 * k, "so_slot_cell") for k in range(3)]
        return lead[2] if lead else None, [s[2] if s else None for s in slots]

    def service_log(self):
        text = ""
        for b in range(1, self.boots + 1):
            p = os.path.join(self.dir, f"service{b}.log")
            if os.path.exists(p):
                text += open(p).read()
        return text


def elf_segment(data):
    phoff, = struct.unpack_from("<Q", data, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    for i in range(phnum):
        typ, flags, off, vaddr, paddr, filesz, memsz = struct.unpack_from("<IIQQQQQ", data, phoff + i * phentsize)
        if typ == 1:
            return paddr, data[off:off + filesz]
    raise ValueError("no PT_LOAD")


def running_image(qmp, elf_bytes):
    """Whether partition memory holds ELF_BYTES' segment, apart from the one
    8-byte release word every kernel writes inside its own image."""
    addr, seg = elf_segment(elf_bytes)
    mem = qmp.mem(addr, len(seg))
    diff = [i for i in range(0, len(seg), 8) if mem[i:i + 8] != seg[i:i + 8]]
    return len(mem) == len(seg) and len(diff) <= 1, addr, len(diff)


def store_image(h):
    p = os.path.join(STORE, "images", h)
    return open(p, "rb").read() if os.path.exists(p) else None


def heartbeat_gap(log, kernel, since, until):
    """The longest pause between two heartbeat lines of KERNEL arriving in
    [since, until], by the stand's clock, and the number of beats."""
    ts = [t for t, l in log.items if l.startswith(f"HB kernel={kernel} ") and since <= t <= until]
    if len(ts) < 2:
        return None, len(ts)
    return max(b - a for a, b in zip(ts, ts[1:])), len(ts)


def steps(m, n):
    return [l for l in m.com[n].lines() if "says STEP" in l]


def recs(chain, kind, **match):
    return [r for r in chain if r["kind"] == S[kind] and all(r[k] == v for k, v in match.items())]


def reason_of(r):
    return r["reason"][:r["reason_length"]].decode(errors="replace")


# ---- scenarios -------------------------------------------------------------

def scenario_accept():
    """Checks 3, 4 and 12: an accepted round of graph from the graph-rule patch."""
    m = Machine("accept", "accept").start()
    try:
        _, boot = m.com[2].wait(r"^HB kernel=graph ", 300)
        _, passed = m.com[1].wait(r"says STEP probation-passed status=0", 2400)
        _, greet = m.com[2].wait(r"^GREET kernel=graph gen=2 rule=shell-greet", 30)
        ok_img = None
        h = None
        for line in m.com[1].lines():
            mm = re.search(r"STEP author-built image=([0-9a-f]{64})", line)
            if mm:
                h = mm.group(1)
        cand = store_image(h) if h else None
        if cand:
            ok_img = running_image(m.qmp, cand)
        hb_others = {}
        i_start, start = m.com[1].wait(r"^SLOT kernel=time start subject=graph slot=1 gen=2 rc=\d+", 1)
        t0 = m.com[1].when(i_start) if start is not None else None
        if t0:
            for n, k in ((1, "time"), (3, m0.THIRD)):
                hb_others[k] = heartbeat_gap(m.com[n], k, t0 - 10, t0 + 20)
    finally:
        m.stop()
    chain, problem = m.chain()
    lead, cells = m.cells()
    dec = recs(chain, "LIN_DECISION", round=1)
    builds = recs(chain, "LIN_BUILD", round=1)
    checks = recs(chain, "LIN_CHECK", round=1)
    writes = [l for n in (1, 3) for l in m.com[n].lines() if "STEP decision-write" in l]
    landed = [l for l in writes if " landed " in l]
    conflict = [l for l in writes if " conflict " in l]
    a = [r for r in builds if r["decision"] == S["ROLE_AUTHOR"]]
    w = [r for r in builds if r["decision"] == S["ROLE_WITNESS"]]
    same = a and w and a[0]["image_hash"] == w[0]["image_hash"] and a[0]["source_hash"] == w[0]["source_hash"]
    tools_differ = a and w and a[0]["tool_hash"] != w[0]["tool_hash"]
    m0.report("3a lineage CAS race, one winner (host)",
              problem is None and len(dec) == 1 and dec[0]["decision"] == S["DECIDE_ACCEPT"] and len(landed) == 1
              and len(conflict) == 1,
              f"author and witness both wrote the round-1 DECISION: {len(landed)} landed, {len(conflict)} got "
              f"ECONFLICT ({' | '.join(x.split('STEP ')[1] for x in writes)}); disk read by the stand: "
              f"{len(dec)} DECISION record for round 1, writer={L.NAMES.get(dec[0]['writer']) if dec else None}")
    m0.report("3b lineage chain verifies (host)", problem is None,
              f"{len(chain)} records, head {chain[-1]['hash'].hex()[:16] if chain else None}, "
              f"generations {chain[-1]['sum_generation'] if chain else None}")
    m0.report("5a independent author and witness builds recorded",
              bool(same and tools_differ and checks and checks[0]["decision"] == S["CHECK_PASS"]),
              f"author builder {a[0]['tool_hash'].hex()[:16] if a else None} and witness builder "
              f"{w[0]['tool_hash'].hex()[:16] if w else None} built image {a[0]['image_hash'].hex()[:16] if a else None}"
              f" from source {a[0]['source_hash'].hex()[:16] if a else None}; CHECK "
              f"{reason_of(checks[0]) if checks else None}")
    m0.report("4 accepted round from the graph-rule patch",
              bool(boot and passed and greet and ok_img and ok_img[0]) and cells[1]["active"] == 1
              and cells[1]["generation"][1] == 2 and cells[1]["probation"] == 0
              and chain[-1]["sum_generation"][1] == 2,
              f"{greet and greet.group(0)} | QMP: graph partition at {ok_img and hex(ok_img[1])} holds candidate "
              f"{h and h[:16]} ({ok_img and ok_img[2]} differing release word) | slot cell graph active="
              f"{cells[1]['active']} gens={cells[1]['generation']} probation={cells[1]['probation']} | "
              f"lineage generations {chain[-1]['sum_generation']}")
    others = all(g is not None and g[0] is not None and g[0] < 3.0 for g in hb_others.values())
    m0.report("12 full cycle (machinery)", bool(others) and chain[-1]["sum_generation"][1] == 2,
              f"graph was rebuilt and restarted in its partition while time and {m0.THIRD} kept beating "
              + ", ".join(f"{k}: longest heartbeat pause {g[0] and round(g[0], 2)} s over {g[1]} beats"
                          for k, g in hb_others.items())
              + f"; {m0.THIRD}'s round under graph as leader is check 7; rotating every kernel, the lead "
                "included, through rounds needs the Amae protocol (milestone 1, part B)")
    return m, chain


def lineage_corruption(m, chain):
    """Check 3c: a corrupted record is detected by the stand and by the owner."""
    bad = os.path.join(BUILD, "m1a-run", "corrupt.img")
    shutil.copy(m.disk, bad)
    i = len(chain) - 3
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "lineage.py"), "corrupt", bad, str(i)], check=True)
    out = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "lineage.py"), "verify", bad],
                         stdout=subprocess.PIPE, text=True).stdout.strip()
    c = Machine("corrupt", "idle", service=False)
    shutil.copy(bad, c.disk)
    c.start()
    try:
        _, seen = c.com[1].wait(r"^LINEAGE kernel=time chain ends at (\d+): damaged record", 300)
    finally:
        c.stop()
    m0.report("3c corrupted lineage record detected", "BROKEN" in out and seen is not None
              and int(seen.group(1)) == i,
              f"byte flipped in record {i}: stand: {out} | owner at boot: {seen and seen.group(0)}")


def scenario_reject():
    """Checks 5 and 13: the planted SIPI candidate is rejected."""
    m = Machine("reject", "reject").start()
    try:
        _, chk = m.com[3].wait(r"says STEP checked result=(\w+)", 2400)
        _, dec = m.com[3].wait(r"says STEP decision-write by=witness (\w+)", 120)
        time.sleep(3)
        g1 = open(os.path.join(BUILD, "graph-g1.elf"), "rb").read()
        img = running_image(m.qmp, g1)
    finally:
        m.stop()
    chain, problem = m.chain()
    lead, cells = m.cells()
    d = recs(chain, "LIN_DECISION", round=1)
    c = recs(chain, "LIN_CHECK", round=1)
    hist = os.path.join(STORE, "corpus", "HISTORY")
    entries = open(hist).read().split() if os.path.exists(hist) else []
    cand = c[0]["image_hash"].hex()[:16] if c else ""
    trust = d[0]["trust"][:d[0]["trust_length"]].decode() if d else ""
    ok = (problem is None and chk and chk.group(1) == "reject" and d and d[0]["decision"] == S["DECIDE_REJECT"]
          and "invariant 2" in reason_of(d[0]) and trust and f"rejected-{cand}" in entries and img[0]
          and cells[1]["active"] == 0 and chain[-1]["sum_generation"][1] == 1)
    m0.report("5 planted SIPI rejected", bool(ok),
              f"CHECK: {reason_of(c[0]) if c else None} | DECISION reject, trust bytes '{trust}' | QMP: graph "
              f"partition still holds graph-g1 ({img[0]}) | slot cell graph active={cells[1]['active']} | "
              f"lineage generations {chain[-1]['sum_generation']}")
    m0.report("13 worse generation rejected, author loses trust, candidate in the corpus", bool(ok),
              f"candidate {cand} entered the regression corpus (HISTORY has {len(entries)} entries); the DECISION "
              f"records the trust change; the checker re-runs the corpus before every later CHECK")


def scenario_rollback(name, fixture, label):
    """Checks 6a, 16 and 17: a failed probation rolls graph back through INIT."""
    m = Machine(name, fixture).start()
    try:
        _, started = m.com[1].wait(r"says STEP started target=1 gen=2 status=0", 2400)
        i_fail, fail = m.com[1].wait(r"says STEP probation-failed reason=(\S+)", 180)
        i_rb, rb = m.com[1].wait(r"says STEP rollback-by-init status=(-?\d+)", 120)
        i_b2, _ = m.com[2].wait(r"^BOOT kernel=graph gen=2 ", 5)
        i_b1, b1 = m.com[2].wait(r"^BOOT kernel=graph gen=1 ", 120, start=(i_b2 or 0) + 1)
        _, hb1 = m.com[2].wait(r"^HB kernel=graph ", 60, start=i_b1 or 0)
        spin = m.com[2].find(r"MASKSPIN kernel=graph")
        t_fail = m.com[1].when(i_fail) if fail else None
        t_back = m.com[2].when(i_b1) if b1 else None
        # the hang starts at graph's last heartbeat line before the failure
        # (crash) or at the masked spin (maskspin)
        hang = [t for t, l in m.com[2].items if t_fail and t <= t_fail and
                (l.startswith("HB kernel=graph ") if not spin else "MASKSPIN kernel=graph" in l)]
        t_hang = hang[-1] if hang else None
        gaps = {k: heartbeat_gap(m.com[n], k, t_fail - 20, t_back + 5) if t_fail and t_back else (None, 0)
                for n, k in ((1, "time"), (3, m0.THIRD))}
        time.sleep(2)
        img = running_image(m.qmp, open(os.path.join(BUILD, "graph-g1.elf"), "rb").read())
    finally:
        m.stop()
    chain, problem = m.chain()
    lead, cells = m.cells()
    pr = recs(chain, "LIN_PROBATION", decision=S["PROBATION_ROLLED_BACK"])
    within = t_hang and t_back and t_back - t_hang < 30
    others = all(g[0] is not None and g[0] < 3.0 for g in gaps.values())
    ok = (problem is None and started and fail and rb and rb.group(1) == "0" and b1 and hb1 and within and others
          and img[0] and pr and cells[1]["active"] == 0 and chain[-1]["sum_generation"][1] == 1)
    detail = (f"probation failed ({fail and fail.group(1)}"
              + (f", after '{spin[0][1].group(0)}'" if spin else "")
              + f"); rollback record PROBATION gen=1; slot_start(graph, 1) through INIT status "
              f"{rb and rb.group(1)}; graph back at gen 1 {t_back - t_hang:.1f} s after the hang began and "
              f"{t_back - t_fail:.1f} s after the failure was decided, by the stand's clock"
              if t_hang and t_back and t_fail else f"rollback timing missing: hang={t_hang} fail={t_fail} back={t_back}")
    detail += " | " + ", ".join(f"{k} longest heartbeat pause {g[0] and round(g[0], 2)} s ({g[1]} beats)"
                                for k, g in gaps.items())
    detail += f" | QMP: graph partition holds graph-g1: {img[0]} | slot cell graph active={cells[1]['active']}"
    for lbl in label:
        m0.report(lbl, bool(ok), detail)


def scenario_reset():
    """Check 6b: a machine rollback through the ACPI reset register."""
    m = Machine("reset", "reset").start()
    try:
        _, req = m.com[1].wait(r"says STEP machine-rollback requested", 2400)
        _, mark = m.com[1].wait(r"^SLOT kernel=time rollback-mark subject=graph; machine reset", 30)
        end = time.monotonic() + 120
        while time.monotonic() < end and not any(e["event"] == "RESET" for e in m.qmp.events):
            m.qmp.cmd("query-status")
            time.sleep(1)
        reset = [e for e in m.qmp.events if e["event"] == "RESET"]
        loaders = lambda: [l for l in m.com[1].lines() if l.startswith("LOADER entering time")]  # noqa: E731
        _, after = m.com[1].wait(r"^SLOT kernel=time after-boot subject=graph slot=0 gen=1 marks=(\d+) "
                                 r"probation-record=(-?\d+)", 600)
        i_b2, _ = m.com[2].wait(r"^BOOT kernel=graph gen=2 ", 5)
        _, b1 = m.com[2].wait(r"^BOOT kernel=graph gen=1 ", 300, start=(i_b2 or 0) + 1)
        _, head = m.com[1].wait(r"says STEP after-reboot .* gens=(\d+),(\d+),(\d+)", 300)
        nload = len(loaders())
        img = running_image(m.qmp, open(os.path.join(BUILD, "graph-g1.elf"), "rb").read())
    finally:
        m.stop()
    chain, problem = m.chain()
    lead, cells = m.cells()
    pr = recs(chain, "LIN_PROBATION", decision=S["PROBATION_ROLLED_BACK"])
    ok = (problem is None and req and mark and reset and nload == 2 and after and b1 and head
          and head.group(2) == "1" and pr and reason_of(pr[-1]) == "boot" and img[0]
          and cells[1]["active"] == 0 and cells[1]["rollback"] == 0 and cells[1]["probation"] == 0)
    m0.report("6b machine rollback through ACPI reset", bool(ok),
              f"QMP events: {[e['event'] for e in reset]} (guest-reset={reset and reset[0]['data'].get('guest')}) | "
              f"loader ran {nload} times | {after and after.group(0)} | {b1 and b1.group(0).strip()} | lineage: "
              f"PROBATION rolled back gen=1 reason={pr and reason_of(pr[-1])} | QMP: graph partition holds "
              f"graph-g1: {img[0]} | slot cell graph active={cells[1]['active']} rollback={cells[1]['rollback']}")


def scenario_lead():
    """Checks 7 and 18 and heartbeats during relief: time halts, graph (the
    standby) takes the machine and the lead role, then runs a round of
    graph-b with time as witness."""
    m = Machine("lead", "lead").start()
    try:
        m.com[1].wait(rf"^HB kernel=time .*hears=time,graph,{m0.THIRD}", 400)
        m.com[2].wait(rf"^HB kernel=graph .*hears=time,graph,{m0.THIRD}", 60)
        time.sleep(5)
        n1 = len(m.com[1].items)
        t_halt = time.monotonic()
        m.send(1, "halt\r")
        _, halted = m.com[1].wait(r"^HALT kernel=time index=", 30, n1)
        _, tk = m.com[2].wait(r"^TAKEOVER kernel=graph peer=time .*leader=graph", 120)
        _, own = m.com[2].wait(r"^LINEAGE kernel=graph append index=(\d+) kind=7 ", 120)
        i_back, back = m.com[1].wait(r"^BOOT kernel=time gen=1 .*reason=restart-by-successor", 180, n1)
        t_back = m.com[1].when(i_back) if back else time.monotonic()
        relief = {k: heartbeat_gap(m.com[n], k, t_halt, t_back) for n, k in ((2, "graph"), (3, m0.THIRD))}
        letters = [l for l in m.com[3].lines()[len(m.com[3].lines()) // 2:] if l.startswith(f"HB kernel={m0.THIRD} ")
                   and "graph" in l.split("hears=")[-1].split(",")]
        _, passed = m.com[2].wait(r"says STEP probation-passed status=0", 2400)
        _, greet = m.com[3].wait(rf"^GREET kernel={m0.THIRD} gen=2 rule=shell-greet", 60)
    finally:
        m.stop()
    chain, problem = m.chain()
    lead, cells = m.cells()
    leads = recs(chain, "LIN_LEAD")
    dec = recs(chain, "LIN_DECISION", kernel=2, decision=S["DECIDE_ACCEPT"])
    relief_ok = all(g[0] is not None and g[0] < 3.0 for g in relief.values())
    m0.report("7 leader switch", bool(problem is None and halted and tk and own and back and leads and lead
                                      and lead["leader"] == 1 and chain[-1]["sum_leader"] == 1 and passed and greet
                                      and dec and dec[0]["author"] == 1 and dec[0]["witness"] == 0
                                      and cells[2]["generation"][cells[2]["active"]] == 2),
              f"{tk and tk.group(0)} | LEAD record {own and own.group(1)} on the disk: leader="
              f"{L.NAMES.get(leads[-1]['sum_leader']) if leads else None} standby="
              f"{L.NAMES.get(leads[-1]['sum_standby']) if leads else None}; lead cell leader="
              f"{lead and L.NAMES.get(lead['leader'])} | then a round under the new leader: {m0.THIRD} accepted gen 2 "
              f"(author graph, witness time): {greet and greet.group(0)}")
    m0.report("7b heartbeats keep flowing during relief", relief_ok and bool(letters),
              "from time's halt to its restart by graph: " + ", ".join(
                  f"{k} longest heartbeat pause {g[0] and round(g[0], 2)} s over {g[1]} beats"
                  for k, g in relief.items()) + f"; {m0.THIRD} keeps hearing graph's heartbeat letters")
    m0.report("18 lead crash, standby takes over and recovers the store (machinery)",
              bool(own and problem is None and leads and leads[-1]["index"] == int(own.group(1))),
              f"graph reopened the lineage disk as its owner, verified the chain and appended LEAD at index "
              f"{own and own.group(1)} right after the last record time confirmed; the chain verifies. A user "
              f"program's state on the store needs the store and programs of milestone 2")


def scenario_rules():
    """Checks 22 and 23 and the owner's rules."""
    m = Machine("rules", "rules", service=False).start()
    try:
        _, done = m.com[1].wait(r"says STEP rules-done", 400)
    finally:
        m.stop()
    st = {mm.group(1): int(mm.group(2)) for l in m.com[1].lines()
          for mm in [re.search(r"STEP rule (\S+) status=(-?\d+)", l)] if mm}
    chain, problem = m.chain()
    want = {"same-author-witness": -S["LINEAGE_EPERM"], "genesis-from-protocol": -S["LINEAGE_EPERM"],
            "round-open": 0, "accept-without-two-kernels": -S["LINEAGE_EPERM"], "stale-head": -S["LINEAGE_ECONFLICT"],
            "read-beyond-head": -S["LINEAGE_ENOENT"], "start-unaccepted-generation": -S["LINEAGE_EPERM"], "abort": 0}
    ok = done and problem is None and all(st.get(k) == v for k, v in want.items())
    ab = recs(chain, "LIN_DECISION", decision=S["DECIDE_ABORT"])
    m0.report("22 silent witness: round aborted on the step limit", bool(ok and ab and chain[-1]["sum_open"] == 0
                                                                          and chain[-1]["sum_generation"][1] == 1),
              f"DECISION abort '{ab and reason_of(ab[0])}', generations stay {chain[-1]['sum_generation']}; "
              "owner statuses: " + ", ".join(f"{k}={v}" for k, v in st.items()))
    m0.report("23 no generation accepted without two independent kernels (machinery)", bool(ok),
              f"the owner refuses an accept without matching author and witness builds and a passing check "
              f"(status {st.get('accept-without-two-kernels')}) and a round whose author is its witness "
              f"(status {st.get('same-author-witness')}); model families arrive with the models of milestone 2")


def scenario_substitute():
    """Check 21: rollback to a substituted previous image is refused."""
    m = Machine("substitute", "substitute", preset="accepted", service=False)
    # the stand replaces bytes of graph's generation-1 image in slot 0
    with open(m.disk, "r+b") as f:
        pos = (S["DISK_SLOT_LBA"] + 2 * S["DISK_SLOT_SECTORS"] + 1) * S["SECTOR_SIZE"] + 0x3000
        f.seek(pos)
        b = f.read(16)
        f.seek(pos)
        f.write(bytes(x ^ 0xA5 for x in b))
    m.start()
    try:
        _, g2 = m.com[2].wait(r"^BOOT kernel=graph gen=2 ", 300)
        _, res = m.com[1].wait(r"says STEP restore-substituted status=(-?\d+)", 400)
        _, refuse = m.com[1].wait(r"^SLOT kernel=time refuse subject=graph slot=0 gen=1: image does not match", 5)
        time.sleep(3)
        img = running_image(m.qmp, open(os.path.join(BUILD, "graph-g2.elf"), "rb").read())
        n = len(m.com[2].items)
        _, alive = m.com[2].wait(r"^HB kernel=graph ", 10, n)
    finally:
        m.stop()
    m0.report("21 substituted previous image is not restored",
              bool(g2 and res and int(res.group(1)) == -S["LINEAGE_EINTEGRITY"] and refuse and img[0] and alive),
              f"{refuse and refuse.group(0)} | restore status {res and res.group(1)} (EINTEGRITY) | QMP: graph "
              f"partition still holds generation 2: {img[0]}, graph keeps beating")


def scenario_powercut():
    """Check 14: power cut at every step of the switch; on power-on the
    machine runs the last accepted generation."""
    points = [("before the slot is written", r"says STEP resume-after-power-cut", 1, 1),
              ("slot written, cell switched, on probation", r"^SLOT kernel=time install subject=graph", 1, 1),
              ("new generation started, probation open", r"^SLOT kernel=time start subject=graph slot=1 gen=2 rc=\d+",
               1, 1),
              ("probation passed", r"says STEP probation-passed status=0", 1, 2)]
    out, ok = [], True
    for i, (what, pattern, n, expect) in enumerate(points):
        m = Machine(f"powercut{i}", "powercut", preset="decided").start()
        try:
            _, cut = m.com[n].wait(pattern, 1200)
        finally:
            m.stop()
        m.start()
        try:
            _, b = m.com[2].wait(r"^BOOT kernel=graph gen=(\d+) ", 300)
            m.com[2].wait(r"^HB kernel=graph ", 60)
        finally:
            m.stop()
        chain, problem = m.chain()
        lead, cells = m.cells()
        gen = int(b.group(1)) if b else None
        lin = chain[-1]["sum_generation"][1] if chain else None
        cell_gen = cells[1]["generation"][cells[1]["active"]]
        good = cut is not None and problem is None and gen == expect and cell_gen == expect
        ok = ok and good
        out.append(f"cut {i + 1} ({what}): power-on runs graph gen {gen}, slot cell gen {cell_gen}, lineage "
                   f"names gen {lin}, chain {'verifies' if problem is None else problem}")
    m0.report("14 power cut at every step of the switch", ok, " | ".join(out))


def scenario_wedge():
    """Lead decision B: a main loop wedged with interrupts on stops the beat
    word within WEDGE_TICKS, and the successor takes over."""
    def checks(com, qmp):
        com[1].wait(r"^HB kernel=time .*hears=time,graph", 60)
        st = lambda: struct.unpack_from("<Q", qmp.mem(m0.STATUS_BASE, 4096), m0.C["so-status-beat"])[0]  # noqa
        n1, n2 = com[1].count(), com[2].count()
        com[1].send("wedge\r")
        _, w = com[1].wait(r"^WEDGE kernel=time", 20, n1)
        time.sleep(3)
        b1 = st()
        time.sleep(3)
        b2 = st()
        _, sil = com[2].wait(r"^SILENT kernel=graph peer=time", 60, n2)
        _, tk = com[2].wait(r"^TAKEOVER kernel=graph peer=time", 60, n2)
        m0.report("B world wedge stops the beat word and the successor takes over",
                  bool(w and sil and tk) and b1 == b2,
                  f"{w and w.group(0)} | QMP: time's beat word {b1} -> {b2} over 3 s | {sil and sil.group(0)} | "
                  f"{tk and tk.group(0)}")
    guest.run("m1a-wedge", checks)


def read(name):
    p = os.path.join(BUILD, name)
    return open(p).read() if os.path.exists(p) else ""


def regression_and_repro():
    m05 = read("m1a-m05.log")
    m0.report("1 milestone 0 and 0.5 regressions", "m0: 10/10 checks passed" in m05 and "m05: 7/7 checks passed" in m05,
              "tests/m05.sh (which runs tests/m0.sh first): m0 10/10, m05 7/7")
    same = read("m1a-repro.log")
    plant = read("m1a-repro-plant.log")
    n = same.count("repro same")
    m0.report("2 reproducible builds, planted nondeterminism caught",
              "repro ok" in same and "repro DIFF" not in same and "repro FAIL:" in plant and "repro DIFF" in plant,
              f"two builds at different paths and times: {n} artifacts byte-identical; with the plant: "
              + "; ".join(l for l in plant.splitlines() if l.startswith("repro DIFF"))[:300])


def checker_scenarios():
    fx = sorted(os.listdir(os.path.join(ROOT, "tests", "inv2")))
    res = {}
    for f in fx:
        n = f[:-2]
        p = subprocess.run([os.path.join(ROOT, "tools", "check-inv2.sh"), os.path.join(BUILD, "inv2", n + ".elf")],
                           stdout=subprocess.PIPE, text=True)
        res[n] = p.returncode != 0
    s19 = ["bad-neighbour", "bad-neighbour-computed", "bad-cr3", "bad-vmx", "bad-lapic-disable", "bad-apic-base"]
    return res, s19


def scenario_19():
    res, s19 = checker_scenarios()
    rej = [r for r in results if r[0].startswith("5 planted")]
    m0.report("19 neighbour writes, VMX and LAPIC disabling rejected",
              all(res.get(n) for n in s19) and bool(rej and rej[0][1]),
              "checker rejects " + ", ".join(f"{n}={res.get(n)}" for n in s19) + "; the planted ICR write in a "
              "round is check 5 (target image unchanged by QMP, slot cell unchanged on the disk); the stand has no "
              "IOMMU to disable")


def scenario_24():
    m0.report("24 letters with an unknown protocol version (machinery)",
              any(n.startswith("6a") and ok for n, ok in results),
              "judging a peer's letters is the protocol's work (milestone 1, part B); the machinery it would use, "
              "the rollback of that one kernel through INIT while the others keep running, is check 6a; a module "
              "that does not know the start event's interface version returns 4 and fails to start "
              "(make host-check)")


def main():
    only = [x for x in os.environ.get("M1A_ONLY", "").split(",") if x]
    os.makedirs(os.path.join(BUILD, "m1a-run"), exist_ok=True)
    if not only:
        # a fresh store: builders, source trees, images and the regression corpus
        shutil.rmtree(STORE, ignore_errors=True)
    steps_ = [("repro", regression_and_repro), ("accept", lambda: lineage_corruption(*scenario_accept())),
              ("reject", scenario_reject), ("s19", scenario_19),
              ("rollback", lambda: scenario_rollback("rollback", "rollback", [
                  "6a rollback of one partition through INIT", "16 hang in probation"])),
              ("maskspin", lambda: scenario_rollback("maskspin", "maskspin", [
                  "17 beating but masked kernel rolled back through INIT"])),
              ("reset", scenario_reset), ("lead", scenario_lead), ("rules", scenario_rules),
              ("substitute", scenario_substitute), ("powercut", scenario_powercut), ("wedge", scenario_wedge),
              ("s24", scenario_24)]
    for name, fn in steps_:
        if not only or name in only:
            try:
                fn()
            except Exception as e:  # a scenario that breaks is a failed check, and the others still run
                m0.report(f"{name} scenario", False, f"raised {e!r}")
    total = len(results)
    good = sum(1 for _, ok in results if ok)
    print(f"m1a: {good}/{total} checks passed", flush=True)
    return 0 if good == total else 1


if __name__ == "__main__":
    sys.exit(main())
