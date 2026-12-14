#!/usr/bin/env python3
"""A host for three copies of the protocol module, outside any kernel.

It runs build/protocol.wasm the way the kernels do (shared/spec.md section 6:
events in their normative order, the imports, the machine requests of section
10 answered by an owner that keeps the lineage by the rules of section 9), on
a simulated clock. The lineage rules come from tools/lineage.py, the
stand's independent oracle, not from the kernels' code. Builds and checks are
simulated: an image is a hash of its source, and a check rejects the patches a
scenario names.

This is the golden-test host of design section 15 ("kernel protocol in Amae:
golden tests for voting, trust, wounds and forgiveness; failure and hang of
every role at every step"); tests/protocol/golden.py drives it. The engine is
wasmtime; an instance can be snapshotted between two steps (memory and the
host's debt, section 7) and restored into a fresh instance.
"""
import hashlib
import json
import os
import struct
import sys

import wasmtime

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import lineage as L  # noqa: E402
from selfos_spec import C, pack, unpack  # noqa: E402

NAMES = ["time", "graph", "graph-b"]
MS = 1_000_000
I32 = wasmtime.ValType.i32()
I64 = wasmtime.ValType.i64()
EV_START, EV_LETTER, EV_SPACE, EV_TIMER, EV_ANSWER, EV_PRESENCE, EV_CONTINUE = range(1, 8)


def pad(b):
    return b + bytes(-len(b) % 4)


def string(b):
    return struct.pack("<I", len(b)) + pad(b)


def event(kind, t, body=b""):
    return struct.pack("<IIQ", kind, 0, t) + body


class Copy:
    """One protocol module instance and the host's debt to it."""

    def __init__(self, world, k, wasm, runs=0, snapshot=None):
        self.world, self.k, self.runs = world, k, runs
        self.store = wasmtime.Store(world.engine)
        linker = wasmtime.Linker(world.engine)
        d = linker.define_func
        d("amae", "letter_send", wasmtime.FuncType([I32] * 4, [I32]), self.letter_send)
        d("amae", "timer_set", wasmtime.FuncType([I64], [I32]), self.timer_set)
        d("amae", "lineage_read", wasmtime.FuncType([I32, I32], [I32]), self.lineage_read)
        d("amae", "lineage_write", wasmtime.FuncType([I32] * 3, [I32]), self.lineage_write)
        d("amae", "slot_stop", wasmtime.FuncType([I32, I32], [I32]), self.slot_stop)
        d("amae", "slot_start", wasmtime.FuncType([I32] * 3, [I32]), self.slot_start)
        d("amae", "console", wasmtime.FuncType([I32] * 3, []), self.console)
        self.inst = linker.instantiate(self.store, wasm)
        ex = self.inst.exports(self.store)
        self.mem, self.alloc, self.step_fn = ex["memory"], ex["amae_alloc"], ex["amae_step"]
        self.answers, self.letters, self.presence, self.timers = [], [], [], []
        self.space = self.more = False
        self.dead = self.frozen = False
        self.steps = 0
        if snapshot:
            memory, debt = snapshot
            grow = len(memory) // 65536 - self.mem.size(self.store)
            if grow > 0:
                self.mem.grow(self.store, grow)
            self.mem.write(self.store, memory, 0)
            self.answers, self.letters, self.presence, self.timers, self.space, self.more = json.loads(debt,
                                                                                                    object_hook=None)
            self.answers = [(a, bytes.fromhex(b)) for a, b in self.answers]
            self.letters = [(a, bytes.fromhex(b)) for a, b in self.letters]
            self.presence = [tuple(p) for p in self.presence]
        else:
            ex["amae_init"](self.store)
            self.started = False

    # ---- the imports
    def read(self, p, n):
        return self.mem.read(self.store, p, p + n)

    def letter_send(self, to, kind, p, n):
        if kind != 1 or n > 4096 or to > 2 or to == self.k:
            return -22
        self.world.post_letter(self.k, to, self.read(p, n))
        return 1

    def timer_set(self, deadline):
        self.timers.append(deadline)
        self.timers.sort()
        return 0

    def lineage_read(self, req, index):
        self.world.machine(self, req, "read", index & 0xFFFFFFFF)
        return 0

    def lineage_write(self, req, p, n):
        if n != C["LINEAGE_RECORD_SIZE"]:
            return -22
        self.world.machine(self, req, "write", self.read(p, n))
        return 0

    def slot_stop(self, req, arg):
        self.world.machine(self, req, "stop", arg)
        return 0

    def slot_start(self, req, k, gen):
        self.world.machine(self, req, "start", (k, gen))
        return 0

    def console(self, stream, p, n):
        text = self.read(p, n).decode(errors="replace")
        self.world.say(self.k, stream, text)

    # ---- events
    def deliver(self, ev):
        n = len(ev)
        p = self.alloc(self.store, n) & 0xFFFFFFFF
        self.mem.write(self.store, ev, p)
        try:
            rc = self.step_fn(self.store, p, n)
        except wasmtime.Trap as e:
            # a trap of the module (memory exhausted, a fault): the instance
            # is unusable, as a kernel's host finds it (spec section 6)
            self.world.say(self.k, 2, f"amae_step trapped: {str(e).splitlines()[0]}")
            self.dead = True
            return -1
        self.steps += 1
        if rc >= 256 or rc not in (0, 1):
            self.world.say(self.k, 2, f"amae_step returned {rc}")
            self.dead = True
        self.more = rc == 1
        return rc

    def start(self, t):
        args = [b"protocol", str(self.k).encode()]
        env = [(b"AMAE_CLOCK", b"monotonic"), (b"AMAE_FATE", b"test"), (b"AMAE_DETERMINISTIC", b"1")]
        body = struct.pack("<II", 1, len(args)) + b"".join(string(a) for a in args)
        body += struct.pack("<IIIQQQI", self.runs, 10000, 32, 5_000_000_000, 0x5E1F05, 1_700_000_000 * 10**9, len(env))
        body += b"".join(string(a) + string(b) for a, b in env)
        self.started = True
        return self.deliver(event(EV_START, t, body))

    def pending(self, t):
        return bool(self.answers or self.letters or self.space or self.presence or self.more or
                    (self.timers and self.timers[0] <= t))

    def step(self, t):
        """Deliver the next event in the normative order; False if none."""
        if self.dead or self.frozen:
            return False
        if self.answers:
            req, b = self.answers.pop(0)
            return self.deliver(event(EV_ANSWER, t, struct.pack("<II", req, len(b)) + pad(b))) is not None
        if self.letters:
            frm, b = self.letters.pop(0)
            return self.deliver(event(EV_LETTER, t, struct.pack("<III", frm, 1, len(b)) + pad(b))) is not None
        if self.space:
            self.space = False
            return self.deliver(event(EV_SPACE, t, struct.pack("<I", self.k))) is not None
        if self.presence:
            k, s = self.presence.pop(0)
            return self.deliver(event(EV_PRESENCE, t, struct.pack("<II", k, s))) is not None
        if self.timers and self.timers[0] <= t:
            d = self.timers.pop(0)
            return self.deliver(event(EV_TIMER, t, struct.pack("<Q", d))) is not None
        if self.more:
            return self.deliver(event(EV_CONTINUE, t)) is not None
        return False

    def snapshot(self):
        """Memory and debt between two steps (section 7)."""
        memory = self.mem.read(self.store, 0, self.mem.data_len(self.store))
        debt = json.dumps([[(a, b.hex()) for a, b in self.answers], [(a, b.hex()) for a, b in self.letters],
                           self.presence, self.timers, self.space, self.more])
        return bytes(memory), debt


class Kernel:
    """What the simulation knows about one kernel: its running generation and
    how that generation behaves."""

    def __init__(self, k):
        self.k, self.gen, self.alive, self.answering = k, 1, True, True
        self.booted = 0
        self.behaviour = None


class World:
    def __init__(self, wasm_path, tasks, reject=(), behaviours=None, quiet=False, leader=0):
        self.engine = wasmtime.Engine()
        self.wasm = wasmtime.Module.from_file(self.engine, wasm_path)
        self.t = 1_000 * MS
        self.quiet = quiet
        self.log = []
        self.reject = set(reject)
        self.behaviours = behaviours or {}
        self.kernels = [Kernel(k) for k in range(3)]
        self.leader = leader
        self.chain = []
        self.later = []  # (time, seq, fn)
        self.seq = 0
        self.runs = [0, 0, 0]
        self.writes = []  # (kernel, kind, status)
        src = hashlib.sha256(b"seed tree").digest()
        for k in range(3):
            self.append(kind=C["LIN_GENESIS"], kernel=k, generation=1, writer=k, source_hash=src,
                        image_hash=self.image_of(src), image_size=4096, reason=b"genesis")
        for mask, params in tasks:
            self.append(kind=C["LIN_TASK"], kernel=mask, writer=0, reason=json.dumps(params).encode())
        self.copies = [None, None, None]
        for k in range(3):
            self.boot(k)
        for k in range(3):
            for j in range(3):
                if j != k:
                    self.copies[k].presence.append((j, 1))

    # ---- lineage
    def append(self, **fields):
        r, raw = L.make_record(self.chain, **fields)
        why = L.rule(self.chain, r)
        assert why is None, why
        self.chain.append(r)
        return r, raw

    @staticmethod
    def image_of(src):
        return hashlib.sha256(b"image of " + src).digest()

    # ---- kernels and copies
    def boot(self, k):
        self.runs[k] += 1
        c = Copy(self, k, self.wasm, runs=self.runs[k] - 1)
        self.copies[k] = c
        kern = self.kernels[k]
        kern.alive = kern.answering = True
        kern.booted = self.t
        c.start(self.t)
        b = self.behaviours.get((k, kern.gen))
        if b == "crash-30s":
            self.at(30_000, lambda: self.crash(k))
        if b == "mask-spin":
            self.at(20_000, lambda: self.freeze(k))
        if b == "letter-version":
            c.bad_version = True

    def crash(self, k):
        self.say(k, 0, "the generation crashes")
        self.kernels[k].alive = False
        self.copies[k].dead = True
        for j in range(3):
            if j != k and self.copies[j]:
                self.at(5_000, lambda j=j: self.copies[j].presence.append((k, 0)))

    def freeze(self, k):
        self.say(k, 0, "the generation spins with interrupts masked; its heartbeat word keeps counting")
        self.copies[k].frozen = True

    def halt(self, k):
        """The kernel stops (as on its shell's halt command); its copy with it.
        When it was the leader, the standby takes the machine over after the
        silence period: it appends LEAD as the machinery does and restarts
        the halted kernel at the generation the lineage names."""
        self.crash(k)
        if k != self.leader:
            return
        standby = self.chain[-1]["sum_standby"]

        def takeover():
            self.leader = standby
            self.append(kind=C["LIN_LEAD"], author=standby, witness=k, writer=standby, reason=b"leader silent")
            self.say(standby, 0, f"TAKEOVER leader={NAMES[standby]}; LEAD appended")
            self.restart(k, self.chain[-1]["sum_generation"][k])
        self.at(10_000, takeover)

    def at(self, ms, fn):
        self.seq += 1
        self.later.append((self.t + ms * MS, self.seq, fn))
        self.later.sort()

    def post_letter(self, frm, to, body):
        c = self.copies[to]
        if not self.kernels[to].alive or c is None:
            return
        if getattr(self.copies[frm], "bad_version", False):
            m = json.loads(body)
            m["v"] = 2
            body = json.dumps(m).encode()
        self.at(2, lambda: c.letters.append((frm, body)) if c is self.copies[to] else None)

    def say(self, k, stream, text):
        line = f"{self.t / 1e9:9.3f} {NAMES[k]:7s} {'says' if stream == 1 else 'complains' if stream == 2 else 'sim'} {text}"
        self.log.append((self.t, k, stream, text))
        if not self.quiet:
            print(line, flush=True)

    # ---- the machine requests (section 10), answered by the owner
    def machine(self, copy, req, op, arg):
        k = copy.k
        delay = 20 if self.leader == k else 40
        if op == "write":
            r = unpack("so_lineage_record", arg)
            if r["kind"] in (C["LIN_BUILD"], C["LIN_CHECK"]):
                delay = 60_000 if r["kind"] == C["LIN_BUILD"] else 20_000
        self.at(delay, lambda: self.serve(copy, req, op, arg))

    def answer(self, copy, req, b):
        if copy is self.copies[copy.k] and not copy.dead:
            copy.answers.append((req, b))

    def serve(self, copy, req, op, arg):
        k = copy.k
        if not self.kernels[self.leader].alive:
            # the request waits with the silent owner and is never answered;
            # the machinery gives a forwarded request up after 300 s with an
            # I/O error (shared/machine/machinery.h, MACH_FORWARD_TICKS)
            size = 40 if op == "write" else 8 if op in ("stop", "start") else 4
            fail = struct.pack("<i", -C["LINEAGE_EIO"]) + bytes(size - 4)
            self.at(300_000, lambda: self.answer(copy, req, fail))
            return
        if op == "read":
            i = len(self.chain) - 1 if arg == 0xFFFFFFFF else arg
            if i >= len(self.chain):
                return self.answer(copy, req, struct.pack("<i", -C["LINEAGE_ENOENT"]))
            raw = pack("so_lineage_record", **self.chain[i])
            return self.answer(copy, req, struct.pack("<i", 0) + raw)
        if op == "write":
            status, index, h = self.write(k, unpack("so_lineage_record", arg))
            self.writes.append((k, unpack("so_lineage_record", arg)["kind"], status))
            return self.answer(copy, req, struct.pack("<iI", status, index) + h)
        if op == "start":
            tk, gen = arg
            if tk == self.leader or tk > 2:
                return self.answer(copy, req, struct.pack("<iI", -22, 0))
            if gen != self.chain[-1]["sum_generation"][tk]:
                return self.answer(copy, req, struct.pack("<iI", -C["LINEAGE_EPERM"], 0))
            self.say(k, 0, f"SLOT start {NAMES[tk]} gen={gen}")
            self.restart(tk, gen)
            return self.answer(copy, req, struct.pack("<iI", 0, 2))
        if op == "stop":
            self.say(k, 0, f"SLOT stop arg={arg:#x}")
            return self.answer(copy, req, struct.pack("<iI", -38, 0))

    def restart(self, k, gen):
        old = self.copies[k]
        if old:
            old.dead = True
        self.kernels[k].gen = gen
        for j in range(3):
            if j != k and not self.copies[j].dead:
                self.copies[j].presence.append((k, 0))
        self.kernels[k].alive = False

        def up():
            self.boot(k)
            for j in range(3):
                if j != k:
                    self.copies[j].presence.append((k, 1))
                    self.copies[k].presence.append((j, 1))
        self.at(3_000, up)

    def write(self, writer, r):
        machinery = r["kind"] in (C["LIN_BUILD"], C["LIN_CHECK"], C["LIN_LEAD"])
        head = self.chain[-1]
        if r["kind"] in (C["LIN_GENESIS"], C["LIN_TASK"]):
            return -C["LINEAGE_EPERM"], 0, bytes(32)
        if not machinery and (r["index"] != len(self.chain) or r["prev_hash"] != head["hash"]):
            return -C["LINEAGE_ECONFLICT"], 0, bytes(32)
        f = {k: r[k] for k in ("kind", "round", "kernel", "generation", "author", "witness", "decision",
                               "task_class", "image_size", "source_hash", "image_hash", "tool_hash")}
        f["reason"] = r["reason"][:r["reason_length"]]
        f["trust"] = r["trust"][:r["trust_length"]]
        f["writer"] = writer
        if r["kind"] == C["LIN_BUILD"]:
            if r["decision"] == C["ROLE_AUTHOR"]:
                patch = f["reason"]
                if patch == b"does-not-apply":
                    # the builder's patch fails: the build request is answered EIO
                    self.say(writer, 0, "BUILD failed: the patch does not apply")
                    return -C["LINEAGE_EIO"], 0, bytes(32)
                f["source_hash"] = hashlib.sha256(r["source_hash"] + patch).digest()
            f["image_hash"] = self.image_of(f["source_hash"])
            f["image_size"] = 8192
            f["tool_hash"] = hashlib.sha256(b"builder %d" % writer).digest()
        if r["kind"] == C["LIN_CHECK"]:
            patch = [x for x in self.chain if x["kind"] == C["LIN_BUILD"] and x["round"] == r["round"]
                     and x["decision"] == C["ROLE_AUTHOR"]]
            name = patch[-1]["reason"][:patch[-1]["reason_length"]].decode() if patch else ""
            bad = name in self.reject
            f["decision"] = C["CHECK_REJECT"] if bad else C["CHECK_PASS"]
            f["reason"] = (b"invariant 2: an ICR write outside the handoff code" if bad else b"verdict pass")
        if len(f["trust"]) > 1024 or len(f["reason"]) > 256:
            return -22, 0, bytes(32)
        rec, raw = L.make_record(self.chain, **f)
        why = L.rule(self.chain, rec)
        if why:
            self.say(writer, 0, f"LINEAGE refuse kind={r['kind']}: {why}")
            return -C["LINEAGE_EPERM"], 0, bytes(32)
        self.chain.append(rec)
        self.say(writer, 0, f"LINEAGE append index={rec['index']} {L.describe(rec)}")
        if r["kind"] == C["LIN_LEAD"]:
            self.leader = r["author"]
        return 0, rec["index"], rec["hash"]

    # ---- running
    def run(self, until_ms, stop=None):
        end = self.t + until_ms * MS
        while self.t < end:
            moved = True
            while moved:
                moved = False
                for c in self.copies:
                    if c and c.pending(self.t):
                        if c.step(self.t):
                            moved = True
                while self.later and self.later[0][0] <= self.t:
                    _, _, fn = self.later.pop(0)
                    fn()
                    moved = True
            if stop and stop(self):
                return True
            nxt = [x[0] for x in self.later[:1]] + [c.timers[0] for c in self.copies if c and c.timers
                                                     and not c.dead and not c.frozen]
            self.t = max(self.t + MS, min(nxt) if nxt else end)
        return False

    def lines(self, pattern=""):
        return [x for x in self.log if pattern in x[3]]

    def decisions(self):
        return [r for r in self.chain if r["kind"] == C["LIN_DECISION"]]


if __name__ == "__main__":
    w = World(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build", "protocol.wasm"),
              tasks=[(2, {"patch": "graph-rule", "class": 1, "limit": 1800, "probation": 20})])
    w.run(600_000)
    for r in w.chain:
        print(L.describe(r))
