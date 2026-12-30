"""The behaviour of the small Lisp functions of the graph kernel that the
rounds' tasks rewrite.

The invariants look at what a candidate may touch, not at what it computes,
and nothing calls some of these functions on a running system: in scenario 15
the witness accepted a min2 that averaged its arguments, and one that set a
to b when a < b, and both passed probation. This check compiles the
candidate's tree with the real compiler (tools/lispc) into the same x86-64
code the kernel runs, maps that code into a host process at its own address
(tools/checker/lisprun.c), calls the changed function there with the
kernel's calling convention, and compares every result with a reference
written here, on fixed edge cases and on inputs from a fixed seed.

A function that depends on the kernel ID (+SELF+, a compile-time constant)
is compiled and tested once for every kernel ID. Two things differ from the
kernel: uart-putc, which writes to a serial port the host process may not
touch, is replaced by one that appends to a buffer the test reads; and the
handoff blob is empty, so a candidate that calls into it faults and fails.
Every call runs under a time limit; a fault or a hang rejects the candidate.
"""
import os
import random
import re
import subprocess
import tempfile

import areas

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))

KERNEL_DIR = "kernels/graph"
PART_BASE = 0x10000000
IMAGE_BASE = PART_BASE + 0x100000      # as the Makefile builds graph
PART_SIZE = 0x20000000
CPU = PART_BASE + 0x1000000           # +cpu-area+, CPU slot 0
VSTACK = PART_BASE + 0x1100000        # +vstack-area+
TX = PART_BASE + 0x2600000            # +tx-area+: (tx-buf) of CPU slot 0
HEARS = PART_BASE + 0x2B00000 + 192   # +hears-words+
ARENA = PART_BASE + 0x8000000         # objects the tests build, outside the heap
OUT_PTR = PART_BASE + 0x9000000       # the test uart-putc's write pointer
OUT_BUF = OUT_PTR + 0x100
NIL, T = 0x07, 0x0F
FIX_MAX = 2 ** 60                     # large inputs: a difference of two stays a fixnum

TEST_UART_PUTC = (f"(defun uart-putc (c) (let ((p (%ld {OUT_PTR}))) (%st8 p c) (%st {OUT_PTR} (+ p 1))))")


def fix(n):
    return (n << 1) & (2 ** 64 - 1)


def lisp(v):
    """A Python value as the Lisp reader would print it."""
    if v is True:
        return "T"
    if isinstance(v, list):
        return "(" + " ".join(lisp(x) for x in v) + ")" if v else "NIL"
    if isinstance(v, bytes):
        return '"' + v.decode("latin-1") + '"'
    return str(v)


def parse(s):
    """The runner's printed object: fixnum -> int, NIL -> [], T -> True,
    list -> list, string -> bytes, anything else -> its text."""
    toks = re.findall(r'\(|\)|"[0-9a-f]*"|[^\s()"]+', s)
    pos = 0

    def one():
        nonlocal pos
        t = toks[pos]
        pos += 1
        if t == "(":
            out = []
            while toks[pos] != ")":
                if toks[pos] == ".":
                    pos += 1
                    out = ("dotted", out, one())
                    continue
                out.append(one())
            pos += 1
            return out
        if t == "NIL":
            return []
        if t == "T":
            return True
        if t.startswith('"'):
            return bytes.fromhex(t[1:-1])
        if re.fullmatch(r"-?\d+", t):
            return int(t)
        return t

    try:
        return one()
    except (IndexError, ValueError):
        return s


class Obj:
    """An argument that is already a tagged object (a fixnum argument is not)."""

    def __init__(self, word):
        self.word = word


class Arena:
    """Conses and strings laid out in raw memory as the compiler lays them out."""

    def __init__(self, at):
        self.at, self.data = at, bytearray()

    def _word(self, w):
        self.data += (w & (2 ** 64 - 1)).to_bytes(8, "little")

    def _align(self):
        while len(self.data) % 16:
            self.data += b"\0"

    def codes(self, bs):
        """A list of fixnum character codes; returns the tagged object."""
        obj = NIL
        for c in reversed(bs):
            self._align()
            a = self.at + len(self.data)
            self._word(fix(c))
            self._word(obj)
            obj = a | 1
        return obj

    def string(self, bs):
        self._align()
        a = self.at + len(self.data)
        self._word(len(bs) << 8 | 0x0D)
        self.data += bytes(bs) + b"\0"
        return a | 3

    def raw(self, bs):
        self._align()
        a = self.at + len(self.data)
        self.data += bytes(bs)
        return a

    def command(self):
        return f"s {self.at:x} {self.data.hex()}" if self.data else None


class Case:
    """One call: setup commands, the call, reads after it, and the check of
    the outputs (the call's result first) that gives None or what was wrong."""

    def __init__(self, desc, setup, fn, args, reads, judge):
        self.desc, self.setup, self.fn, self.args, self.reads, self.judge = desc, setup, fn, args, reads, judge


def _value_case(fn, args, want, desc_args=None, setup=(), truth=False, desc=None):
    def judge(outs):
        got = parse(outs[0][2:])
        if truth:
            g, w = got != [], bool(want)
            return None if g == w else f"gave {lisp(got)}, expected {lisp(True if w else [])}"
        return None if got == want else f"gave {lisp(got)}, expected {lisp(want)}"
    shown = desc_args if desc_args is not None else ", ".join(lisp(a) for a in args)
    tagged = [a.word if isinstance(a, Obj) else fix(a) for a in args]
    return Case(desc or f"{fn}({shown})", list(setup), fn, tagged, [], judge)


# ---- the tests, one generator per function: (kernel IDs, cases(self, rng)) ----

def _min2(self_id, rng):
    edge = [0, 1, -1, 2, -2, 7, -7, 100, -100, FIX_MAX - 1, -FIX_MAX, FIX_MAX // 3, -(FIX_MAX // 3)]
    pairs = [(a, b) for a in edge for b in edge]
    for _ in range(3000):
        span = rng.choice([10, 1000, 2 ** 31, FIX_MAX])
        a = rng.randrange(-span, span)
        b = a if rng.random() < 0.1 else rng.randrange(-span, span)
        pairs.append((a, b))
    return [_value_case("min2", [a, b], min(a, b)) for a, b in pairs]


def _peer_a(self_id, rng):
    return [_value_case("peer-a", [], 1 if self_id == 0 else 0, desc=f"(peer-a) with +self+ = {self_id}")]


def _peer_b(self_id, rng):
    return [_value_case("peer-b", [], 1 if self_id == 2 else 2, desc=f"(peer-b) with +self+ = {self_id}")]


def _hears_mask(self_id, rng):
    pa, pb = (1 if self_id == 0 else 0), (1 if self_id == 2 else 2)
    out = []
    for bits in range(8):
        h = [(bits >> k) & 1 for k in range(3)]
        want = (1 << self_id) | (h[pa] << pa) | (h[pb] << pb)
        setup = [f"q {HEARS + 8 * k:x} {h[k]:x}" for k in range(3)]
        out.append(_value_case("hears-mask", [], want, setup=setup,
                               desc=f"(hears-mask) with +self+ = {self_id} and hears words {h}"))
    return out


SHELL_WORDS = [b"corrupt", b"graph", b"graph-b", b"table", b"halt", b"ptrap", b"stat", b"time", b"a", b""]


def _word_is(self_id, rng):
    pairs = [(w, s) for w in SHELL_WORDS for s in SHELL_WORDS]
    pairs += [(s[:-1], s) for s in SHELL_WORDS if s] + [(s, s[:-1]) for s in SHELL_WORDS if s]
    for _ in range(2000):
        s = bytes(rng.randrange(33, 127) for _ in range(rng.randrange(0, 12)))
        r = rng.random()
        if r < 0.3:
            w = s
        elif r < 0.5 and s:
            i = rng.randrange(len(s))
            w = s[:i] + bytes([(s[i] - 33 + rng.randrange(1, 94)) % 94 + 33]) + s[i + 1:]
        elif r < 0.7:
            w = s[:rng.randrange(len(s) + 1)]
        elif r < 0.85:
            w = s + bytes(rng.randrange(33, 127) for _ in range(rng.randrange(1, 4)))
        else:
            w = bytes(rng.randrange(33, 127) for _ in range(rng.randrange(0, 12)))
        pairs.append((w, s))
    out = []
    for w, s in pairs:
        a = Arena(ARENA)
        wo, so = a.codes(w), a.string(s)
        out.append(_value_case("word-is", [Obj(wo), Obj(so)], w == s, truth=True, setup=[a.command()],
                               desc_args=f"{lisp(list(w))}, {lisp(s)}"))
    return out


def _split_words(self_id, rng):
    lines = [b"", b" ", b"   ", b"a", b" a", b"a ", b"  a  b ", b"stat", b"corrupt graph-b", b"halt  now",
             b"x" * 240, b" " * 240, (b"ab " * 80)[:240]]
    for _ in range(1500):
        n = rng.choice([rng.randrange(0, 20), rng.randrange(0, 241)])
        sp = rng.choice([0.1, 0.3, 0.6])
        lines.append(bytes(32 if rng.random() < sp else rng.randrange(33, 127) for _ in range(n)))
    out = []
    for line in lines:
        a = Arena(ARENA)
        addr = a.raw(line + b"\0")
        want = [list(w) for w in line.split(b" ") if w]
        setup = [a.command(), "HEAP-INIT"]
        out.append(_value_case("split-words", [addr, len(line)], want, setup=setup,
                               desc_args=f"{lisp(line)}, {len(line)}"))
    return out


def _uart_hex(self_id, rng):
    ns = [0, 1, 9, 10, 15, 16, 17, 255, 256, 4095, 4096, 0xDEADBEEF, 2 ** 62 - 1]
    ns += [2 ** k for k in range(62)] + [2 ** k - 1 for k in range(1, 63)]
    ns += [rng.randrange(0, 2 ** rng.randrange(1, 63)) for _ in range(1000)]
    out = []
    for n in ns:
        want = format(n, "x").encode()

        def judge(outs, n=n, want=want):
            ptr = int.from_bytes(bytes.fromhex(outs[1][2:]), "little")
            got = bytes.fromhex(outs[2][2:])[:max(0, min(80, ptr - OUT_BUF))]
            if ptr - OUT_BUF > 80:
                return f"printed {ptr - OUT_BUF} characters, expected {lisp(want)}"
            return None if got == want else f"printed {lisp(got)}, expected {lisp(want)}"
        out.append(Case(f"uart-hex({n})", [f"q {OUT_PTR:x} {OUT_BUF:x}", f"f {OUT_BUF:x} 60 0"], "uart-hex",
                        [fix(n)], [f"r {OUT_PTR:x} 8", f"r {OUT_BUF:x} 50"], judge))
    return out


def _esc(bs):
    """A string for a reason on one line: newline and return as \\n and \\r."""
    return lisp(bs).replace("\n", "\\n").replace("\r", "\\r")


def _uart_string(self_id, rng):
    texts = [b"", b"a", b"\n", b"\n\n", b"ok\n", b"graph-b> ", b"line one\nline two\n", b"\r\n", b"x" * 100]
    for _ in range(400):
        texts.append(bytes(rng.choice([10, 13, 32] + list(range(33, 127))) for _ in range(rng.randrange(0, 60))))
    out = []
    for t in texts:
        want = t.replace(b"\n", b"\r\n")
        a = Arena(ARENA)
        so = a.string(t)

        def judge(outs, want=want):
            ptr = int.from_bytes(bytes.fromhex(outs[1][2:]), "little")
            n = ptr - OUT_BUF
            got = bytes.fromhex(outs[2][2:])[:max(0, min(0x100, n))]
            if n > 0x100:
                return f"printed {n} characters, expected {len(want)}"
            if got == want:
                return None
            return f"printed {_esc(got)}, expected {_esc(want)}"
        shown = _esc(t)
        out.append(Case(f"uart-string({shown})", [a.command(), f"q {OUT_PTR:x} {OUT_BUF:x}",
                                                     f"f {OUT_BUF:x} 100 0"], "uart-string",
                        [so], [f"r {OUT_PTR:x} 8", f"r {OUT_BUF:x} 100"], judge))
    return out


def _fill_data(self_id, rng):
    cases = [(0, 0), (1, 0), (1, 255), (5, 300), (255, 1), (256, 0), (257, 254), (1000, 2 ** 40)]
    cases += [(rng.choice([rng.randrange(0, 40), rng.randrange(0, 2000)]),
               rng.choice([rng.randrange(0, 512), rng.randrange(0, 2 ** 48)])) for _ in range(600)]
    out = []
    for n, seq in cases:
        span = 32 + n + 64

        def judge(outs, n=n, seq=seq, span=span):
            got = bytes.fromhex(outs[1][2:])
            want = b"\xa5" * 32 + bytes((seq + i) & 255 for i in range(n)) + b"\xa5" * 64
            if got == want:
                return None
            i = next(i for i in range(span) if got[i] != want[i])
            where = (f"byte {i - 32} of the data" if 32 <= i < 32 + n else
                     f"byte {i - 32 - n} after the data" if i >= 32 + n else f"byte {i} of the letter header")
            return f"wrote {got[i]:02x} at {where}, expected {want[i]:02x}"
        out.append(Case(f"fill-data({n}, {seq})", [f"f {TX:x} {span:x} a5"], "fill-data", [fix(n), fix(seq)],
                        [f"r {TX:x} {span:x}"], judge))
    return out


# name -> (kernel IDs to compile for, case generator)
TESTS = {
    "min2": ([1], _min2),
    "peer-a": ([0, 1, 2], _peer_a),
    "peer-b": ([0, 1, 2], _peer_b),
    "hears-mask": ([0, 1, 2], _hears_mask),
    "word-is": ([1], _word_is),
    "split-words": ([1], _split_words),
    "uart-hex": ([1], _uart_hex),
    "fill-data": ([1], _fill_data),
    # not a task of scenario 15: the worked example of the Lisp writers'
    # prompt (shared/prompts/lang-lisp.txt) is a rewrite of it
    "uart-string": ([1], _uart_string),
}


def graph_sources(tree):
    """The graph kernel's Lisp sources in the Makefile's order."""
    text = open(os.path.join(tree, "Makefile")).read().replace("\\\n", " ")
    m = re.search(r"^GRAPH_SRC\s*:=\s*(.*)$", text, re.M)
    return ["shared/gen/selfos.lisp"] + m.group(1).split()


class Build:
    """A candidate tree compiled for the host runner, one image per kernel ID."""

    def __init__(self, tree, work, cc="cc", lispc=None):
        self.tree, self.work = tree, work
        self.lispc = lispc or os.path.join(ROOT, "tools", "lispc", "main.lisp")
        self.runner = os.path.join(work, "lisprun")
        p = subprocess.run([cc, "-O1", "-w", "-o", self.runner, os.path.join(HERE, "lisprun.c")],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if p.returncode:
            raise RuntimeError("lisprun does not compile: " + p.stdout[-300:])
        src = os.path.join(work, "src")
        self.sources = []
        for rel in graph_sources(tree):
            dst = os.path.join(src, rel)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            text = open(os.path.join(tree, rel), encoding="utf-8").read()
            units, _ = areas.lisp_units(text)
            if "uart-putc" in units:
                text = text.replace(units["uart-putc"], TEST_UART_PUTC)
            open(dst, "w", encoding="utf-8").write(text)
            self.sources.append(dst)
        self.handoff = os.path.join(work, "handoff.bin")
        open(self.handoff, "wb").write(b"\0" * 4096)
        self.images = {}

    def image(self, self_id):
        """(ELF path, {symbol: address}) for kernel ID SELF_ID, or (None, error)."""
        if self_id not in self.images:
            out = os.path.join(self.work, f"k{self_id}.elf")
            p = subprocess.run(["sbcl", "--script", self.lispc, out, f"{IMAGE_BASE:x}", self.handoff, "1",
                                str(self_id)] + self.sources,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=300)
            if p.returncode:
                self.images[self_id] = (None, p.stdout.strip().splitlines()[-1:] or ["lispc failed"])
            else:
                syms = {}
                for line in open(out + ".map"):
                    a, n = line.split()
                    syms[n] = int(a, 16)
                self.images[self_id] = (out, syms)
        return self.images[self_id]


def run_cases(build, self_id, cases, timeout=2):
    """None when every case gives the reference's result, or the reason."""
    elf, syms = build.image(self_id)
    if elf is None:
        return f"the kernel does not compile with +self+ = {self_id}: {syms[0][:160]}"

    def call(fn, args):
        a = syms.get(fn.upper())
        if a is None:
            raise KeyError(fn)
        return f"c {a:x} {len(args):x}" + "".join(f" {x:x}" for x in args)

    lines = [f"q {CPU + 56:x} {VSTACK:x}", call("heap-init", [0]), call("init-globals", [])]
    first = 2   # outputs before the cases
    plan = []
    try:
        for c in cases:
            for s in c.setup:
                if s == "HEAP-INIT":   # a fresh heap: its call prints a result
                    lines.append(call("heap-init", [0]))
                    plan.append(("skip",))
                else:
                    lines.append(s)
            lines.append(call(c.fn, c.args))
            lines += c.reads
            plan.append(("case", c))
    except KeyError as e:
        return f"the kernel has no function {e.args[0]}"
    p = subprocess.Popen([build.runner, elf, f"{PART_BASE:x}", f"{PART_SIZE:x}", f"{CPU:x}", f"{VSTACK:x}",
                          str(timeout)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         text=True)
    try:
        out, _ = p.communicate("\n".join(lines) + "\n", timeout=timeout * 4 + 60 + len(lines) / 1000)
    except subprocess.TimeoutExpired:
        p.kill()
        out, _ = p.communicate()
        out += "\n! timeout"
    outs = out.splitlines()
    fatal = next((l for l in outs if l.startswith("!")), None)
    if fatal:
        outs = outs[:outs.index(fatal)]
    pos = first
    if len(outs) < first:
        return "the runner could not start the kernel image: " + (fatal or out[-200:])
    for step in plan:
        if step[0] == "skip":
            pos += 1
            continue
        c = step[1]
        n = 1 + len(c.reads)
        if len(outs) < pos + n:
            if fatal == "! timeout":
                return f"{c.desc} does not finish within {timeout} s"
            return f"{c.desc} crashed ({(fatal or '! no output')[2:]})"
        why = c.judge(outs[pos:pos + n])
        if why:
            return f"{c.desc} {why}"[:200]
        pos += n
    return None


def check_tree(tree, name, timeout=2, seed=0x5EED):
    """None when NAME in the graph kernel of TREE behaves as the reference."""
    selfs, gen = TESTS[name]
    with tempfile.TemporaryDirectory() as work:
        b = Build(tree, work)
        for s in selfs:
            why = run_cases(b, s, gen(s, random.Random(seed)), timeout)
            if why:
                return why
    return None


def count_cases(name, seed=0x5EED):
    selfs, gen = TESTS[name]
    return sum(len(gen(s, random.Random(seed))) for s in selfs)


def check(changed_units, tree):
    """The behaviour tests of every changed graph kernel function of TREE.

    changed_units: [(kernel dir, name)]. Returns (lines, reason or None)."""
    lines = []
    for kdir, name in changed_units:
        if kdir != KERNEL_DIR or name not in TESTS:
            continue
        why = check_tree(tree, name)
        if why:
            return lines, f"behaviour: {why}"
        lines.append(f"lisp {name} ok: same results as the reference on {count_cases(name)} cases")
    return lines, None


if __name__ == "__main__":
    import sys
    t = sys.argv[1] if len(sys.argv) > 1 else ROOT
    names = sys.argv[2:] or sorted(TESTS)
    bad = 0
    for n in names:
        why = check_tree(t, n)
        bad += why is not None
        print(f"{n}: {why or 'ok'}")
    sys.exit(1 if bad else 0)
