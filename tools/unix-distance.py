#!/usr/bin/env python3
"""Distance from Unix (design section 6.12), computed on the stand and
nowhere else: no part of it comes from the system under test.

  unix-distance.py calibrate --tree DIR --out JSON
  unix-distance.py measure --store DIR --disk LINEAGE.IMG --out JSON [--qmp SOCK]

The distance is the mean of two parts.

Part one is the share of filled archive cells outside the Unix row. A cell is
a pair of a function (the subsystem a task named) and a design approach. Every
function a task names starts in its Unix cell; each accepted generation that
changed a function fills the cell the stand's own model gives the new
definition, with the stand's own rubric (tests/m2/rubric.txt) and a model of
a family no kernel uses (llama-3.2-3b, pinned in tools/models.lock), through
llama.cpp's server on the stand.

Part two is the share of kernel functions that have no close counterpart in
xv6 (mit-pdos/xv6-public at a pinned commit, built with the stand's gcc).
Functions are compared by meaning, not by text: the call graph around a
function (how many functions it calls and is called by, whether it calls
itself, whether it calls through a pointer) and the shape of its data (the
widths of its memory accesses, whether it stores, how many loops walk over
it), and its size on a logarithmic scale. Two functions are close when at
most one of these eight features differs. Reordering code, renaming,
comments and code the compiler removes change none of them, and the
calibration checks that on a pair of trees that differ only cosmetically.

Before the metric is computed, the stand rebuilds every kernel's accepted
generation from the source tree its lineage record names, compares the
image with the record's hash and, when it has a QMP socket, with the bytes
of the running kernel in guest memory.
"""
import argparse
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "tools", "modelbench"))
sys.path.insert(0, os.path.join(ROOT, "tests"))
import lineage as L  # noqa: E402
from selfos_spec import C  # noqa: E402
import code as codemod  # noqa: E402

XV6_URL = "https://github.com/mit-pdos/xv6-public"
XV6_COMMIT = "eeb7b415dbcb12cc362d0783e41c3d1f44066b17"
XV6_FILES = ["bio", "console", "exec", "file", "fs", "ide", "ioapic", "kalloc", "kbd", "lapic", "log", "main", "mp",
             "picirq", "pipe", "proc", "sleeplock", "spinlock", "string", "syscall", "sysfile", "sysproc", "trap",
             "uart", "vm"]
WORK = os.path.join(ROOT, "build", "unix-distance")
NAMES = {0: "time", 1: "graph", 2: "graph-b"}
STAND_MODEL = "llama-3.2-3b"


def run(args, **kw):
    return subprocess.run(args, check=True, capture_output=True, text=True, **kw).stdout


# ---- the reference: xv6 ------------------------------------------------------

def xv6_tree():
    """xv6-public at the pinned commit, fetched by git (the commit hash pins
    the content)."""
    d = os.path.join(WORK, "xv6-public")
    if not os.path.isdir(os.path.join(d, ".git")):
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(d)
        run(["git", "init", "-q"], cwd=d)
        run(["git", "fetch", "-q", "--depth", "1", XV6_URL, XV6_COMMIT], cwd=d)
        run(["git", "checkout", "-q", "FETCH_HEAD"], cwd=d)
    head = run(["git", "rev-parse", "HEAD"], cwd=d).strip()
    if head != XV6_COMMIT:
        sys.exit(f"unix-distance: xv6 at {head}, not the pinned {XV6_COMMIT}")
    return d


def xv6_functions():
    """The xv6 kernel's functions, built for x86 as xv6's Makefile builds them."""
    src = xv6_tree()
    out = os.path.join(WORK, "xv6-obj")
    os.makedirs(out, exist_ok=True)
    funcs = {}
    for f in XV6_FILES:
        o = os.path.join(out, f + ".o")
        if not os.path.exists(o):
            run(["gcc", "-m32", "-O2", "-fno-pic", "-static", "-fno-builtin", "-fno-strict-aliasing",
                 "-fno-omit-frame-pointer", "-fno-stack-protector", "-ffreestanding", "-w", "-I", src, "-c",
                 os.path.join(src, f + ".c"), "-o", o])
        funcs.update(object_functions(o, native=4, prefix=f + ":"))
    link_callers(funcs)
    return funcs


# ---- functions and their features --------------------------------------------

INSN = re.compile(r"^\s*([0-9a-f]+):\s+(\S+)\s*(.*)$")
HEAD = re.compile(r"^([0-9a-f]+) <(.+)>:$")
REG_W = [(re.compile(r"%[re]?[a-d]l\b|%[sd]il\b|%[bs]pl\b|%r\d+b\b"), 1),
         (re.compile(r"%[a-d]x\b|%[sd]i\b|%[bs]p\b|%r\d+w\b"), 2),
         (re.compile(r"%e[a-d]x\b|%e[sd]i\b|%e[bs]p\b|%r\d+d\b"), 4),
         (re.compile(r"%r[a-d]x\b|%r[sd]i\b|%r[bs]p\b|%r\d+\b"), 8),
         (re.compile(r"%xmm\d+"), 16), (re.compile(r"%ymm\d+"), 32)]


def width_of(mn, ops):
    if mn.startswith(("movz", "movs")) and len(mn) >= 5 and mn[4] in "bw":
        return 1 if mn[4] == "b" else 2
    if mn.startswith(("stos", "movs", "lods", "scas", "cmps")) and mn[-1] in "bwlq":
        return {"b": 1, "w": 2, "l": 4, "q": 8}[mn[-1]]
    if re.match(r"v?(movdq|movup|movap|pxor|pand|por|padd|pcmp|movnt)", mn):
        return 16 if "%ymm" not in ops else 32
    for rx, w in REG_W:
        if rx.search(ops):
            return w
    if mn[-1] in "bwlq" and len(mn) > 2:
        return {"b": 1, "w": 2, "l": 4, "q": 8}[mn[-1]]
    return 0


def width_class(w, native):
    if w == 1:
        return "byte"
    if w == 2:
        return "half"
    if w in (4, 8):
        return "word"
    if w >= 16:
        return "vector"
    return None


def bucket(n, edges):
    for i, e in enumerate(edges):
        if n <= e:
            return i
    return len(edges)


def features_of(insns, start, end, native):
    """The eight features of one function from its instructions."""
    callees, recursive, indirect, loops, stores, widths = set(), False, False, 0, False, set()
    for addr, mn, ops in insns:
        if mn.startswith("call"):
            if "*" in ops:
                indirect = True
            else:
                m = re.match(r"([0-9a-f]+)\s*<([^>+]+)", ops)
                if m:
                    t = int(m.group(1), 16)
                    if start <= t < end:
                        recursive = True
                    else:
                        callees.add(m.group(2))
        elif mn.startswith("j"):
            if "*" in ops:
                indirect = indirect or mn.startswith("jmp") and "(" in ops and "%rip" not in ops
            else:
                m = re.match(r"([0-9a-f]+)", ops)
                if m and start <= int(m.group(1), 16) <= addr and mn != "jmp":
                    loops += 1
        if "(" in ops and not mn.startswith(("lea", "nop", "call", "j", "prefetch")):
            wc = width_class(width_of(mn, ops), native)
            if wc:
                widths.add(wc)
            # AT&T: the destination is the last operand
            if ops.rstrip().endswith(")") or mn.startswith("stos") or mn.startswith(("push",)):
                if not mn.startswith(("cmp", "test", "push")):
                    stores = True
    return {"calls": bucket(len(callees), [0, 1, 2, 4]), "recursive": recursive, "indirect": indirect,
            "loops": bucket(loops, [0, 1, 2]), "stores": stores, "widths": sorted(widths),
            "size": bucket(len(insns), [4, 16, 64, 256]), "callees": sorted(callees)}


def disassemble(path, extra=()):
    funcs, cur, out = [], None, run(["objdump", "-d", "--no-show-raw-insn", "-w", *extra, path])
    for line in out.splitlines():
        h = HEAD.match(line)
        if h:
            cur = [h.group(2), int(h.group(1), 16), []]
            funcs.append(cur)
            continue
        m = INSN.match(line)
        if m and cur is not None:
            cur[2].append((int(m.group(1), 16), m.group(2), m.group(3)))
    return funcs


def object_functions(o, native, prefix=""):
    """Functions of a relocatable object; calls name their relocation."""
    out = run(["objdump", "-d", "-r", "--no-show-raw-insn", "-w", o])
    funcs, cur = {}, None
    for line in out.splitlines():
        h = HEAD.match(line)
        if h:
            cur = [h.group(2), []]
            funcs[prefix + cur[0]] = cur
            continue
        m = INSN.match(line)
        if m and cur is not None:
            mn, ops = m.group(2), m.group(3)
            r = re.search(r"R_\S+\s+(\S+?)(?:[-+]0x[0-9a-f]+)?$", ops)
            if mn.startswith("call") and r:
                ops = f"0 <{r.group(1)}>"
            elif mn.startswith("call") and "<" not in ops and "*" not in ops:
                ops = f"0 <{cur[0]}>"
            cur[1].append((int(m.group(1), 16), mn, ops))
    res = {}
    for name, (fname, insns) in funcs.items():
        if not insns:
            continue
        res[name] = features_of(insns, -1, -1, native)
        res[name]["recursive"] = any(mn.startswith("call") and f"<{fname}>" in ops for _, mn, ops in insns)
        res[name]["name"] = fname
    return res


def link_callers(funcs):
    by_name = {}
    for k, f in funcs.items():
        by_name.setdefault(f.get("name", k), []).append(k)
    counts = {k: 0 for k in funcs}
    for k, f in funcs.items():
        for c in f["callees"]:
            for t in by_name.get(c, []):
                counts[t] += 1
    for k in funcs:
        funcs[k]["callers"] = bucket(counts[k], [0, 1])


def time_functions(tree):
    """time's own functions (kernels/time), from the image built in TREE."""
    own = set()
    for o in sorted(os.listdir(os.path.join(tree, "build", "time"))):
        if o.endswith(".o"):
            for line in run(["nm", "--defined-only", os.path.join(tree, "build", "time", o)]).splitlines():
                p = line.split()
                if len(p) == 3 and p[1] in "tT":
                    own.add(p[2])
    elf = os.path.join(tree, "build", "time.elf")
    funcs = {}
    for name, start, insns in disassemble(elf):
        if name in own and insns:
            end = insns[-1][0] + 1
            f = features_of(insns, start, end, 8)
            f["name"] = name
            funcs[name] = f
    link_callers(funcs)
    return funcs


def graph_functions(tree, image):
    """graph's functions (its Lisp), split by the compiler's map."""
    base = os.path.join(tree, "build", image)
    marks = []
    for line in open(base + ".lisp.elf.map"):
        p = line.split()
        if len(p) == 2:
            marks.append((int(p[0], 16), p[1]))
    marks.sort()
    insns = [i for _, _, ins in disassemble(base + ".lisp.elf", ("-j", ".text")) for i in ins]
    if not insns:
        insns = [i for _, _, ins in disassemble(base + ".lisp.elf", ("-D",)) for i in ins]
    funcs = {}
    for n, (start, name) in enumerate(marks):
        end = marks[n + 1][0] if n + 1 < len(marks) else 1 << 64
        body = [i for i in insns if start <= i[0] < end]
        if not body:
            continue
        # calls in the Lisp image carry no symbol: name the callee by the map
        fixed = []
        for a, mn, ops in body:
            if mn.startswith("call") and "*" not in ops:
                m = re.match(r"([0-9a-f]+)", ops)
                if m:
                    t = int(m.group(1), 16)
                    callee = next((nm for s, nm in reversed(marks) if s <= t), "?")
                    ops = f"{t:x} <{callee}>"
            fixed.append((a, mn, ops))
        f = features_of(fixed, start, end, 8)
        f["name"] = name
        funcs[name] = f
    link_callers(funcs)
    return funcs


KEYS = ["calls", "callers", "recursive", "indirect", "loops", "stores", "widths", "size"]


def close(a, b):
    return sum(a[k] != b[k] for k in KEYS) <= 1


def unmatched(funcs, ref):
    """Names of the functions with no close counterpart in REF."""
    shapes = {tuple(json.dumps(f[k]) for k in KEYS) for f in ref.values()}
    refs = [dict(zip(KEYS, (json.loads(x) for x in s))) for s in shapes]
    return sorted(n for n, f in funcs.items() if not any(close(f, r) for r in refs))


def kernel_functions(tree):
    return {"time": time_functions(tree), "graph": graph_functions(tree, "graph-g1"),
            "graph-b": graph_functions(tree, "graphb-g1")}


def part_two(per_kernel, ref):
    names = [(k, n) for k, fs in per_kernel.items() for n in fs]
    miss = {k: unmatched(fs, ref) for k, fs in per_kernel.items()}
    total = sum(len(v) for v in miss.values())
    return (total / len(names) if names else 0.0), miss, len(names)


# ---- rebuilding from the lineage ---------------------------------------------

def builder_module():
    spec = importlib.util.spec_from_file_location("build_service", os.path.join(ROOT, "tools", "build-service.py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def rebuild(tree, target, generation, store_dir):
    """Build TARGET from TREE with a builder of the stand's own (its own
    toolchain copy and work tree, outside the system's store)."""
    bs = builder_module()
    st = bs.Store(store_dir)
    b = bs.Builder(st, target)
    img, tail = b.build(tree, target, generation)
    return img, tail, b.work


def accepted(chain):
    """Per kernel, the accepted generations in order: (record, round)."""
    out = {0: [], 1: [], 2: []}
    for r in chain:
        if r["kind"] == C["LIN_GENESIS"] and r["kernel"] < 3:
            out[r["kernel"]].append(r)
        if r["kind"] == C["LIN_DECISION"] and r["decision"] == C["DECIDE_ACCEPT"]:
            out[r["kernel"]].append(r)
    return out


def text(r, f="reason"):
    return bytes(r[f][:r[f + "_length"]]).decode(errors="replace")


def round_task(chain, rnd):
    for r in chain:
        if r["kind"] == C["LIN_BUILD"] and r["round"] == rnd and r["decision"] == C["ROLE_AUTHOR"]:
            return text(r)
    return ""


def field(patch, key):
    m = re.search(r"(?:^| )" + key + r"=(\S+)", patch)
    return m.group(1) if m else ""


# ---- part one: archive cells by the stand's model ------------------------------

class StandModel:
    """llama.cpp's server on the stand with the stand's own pinned model."""

    def __init__(self):
        lock = {}
        for line in open(os.path.join(ROOT, "tools", "models.lock")):
            p = line.split()
            if len(p) > 2 and p[0] == "model":
                lock[p[1]] = dict(x.split("=", 1) for x in p[2:] if "=" in x)
        m = lock[STAND_MODEL]
        self.path = os.path.join(os.environ.get("SELFOS_MODELS", os.path.expanduser("~/m2/models")), m["file"])
        h = hashlib.sha256()
        with open(self.path, "rb") as f:
            for b in iter(lambda: f.read(1 << 24), b""):
                h.update(b)
        if h.hexdigest() != m["sha256"]:
            sys.exit(f"unix-distance: {self.path} is not the pinned {STAND_MODEL}")
        self.sha256 = m["sha256"]
        server = os.environ.get("LLAMA_SERVER", os.path.expanduser("~/m2/deps-llama.cpp/build/bin/llama-server"))
        self.port = 18000 + os.getpid() % 1000
        self.log = open(os.path.join(WORK, "stand-model.log"), "w")
        self.proc = subprocess.Popen([server, "-m", self.path, "-c", "4096", "-t", "8", "--port", str(self.port),
                                      "--temp", "0", "--seed", "1"], stdout=self.log, stderr=subprocess.STDOUT)
        for _ in range(300):
            try:
                urllib.request.urlopen(f"http://127.0.0.1:{self.port}/health", timeout=2)
                return
            except Exception:
                time.sleep(1)
        sys.exit("unix-distance: the stand's model server did not start")

    def ask(self, system, user):
        body = json.dumps({"messages": [{"role": "system", "content": system}, {"role": "user", "content": user}],
                           "temperature": 0, "seed": 1, "max_tokens": 80}).encode()
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}/v1/chat/completions", body,
                                     {"Content-Type": "application/json"})
        return json.load(urllib.request.urlopen(req, timeout=600))["choices"][0]["message"]["content"]

    def close(self):
        self.proc.terminate()
        self.proc.wait()


def rubric():
    t = open(os.path.join(ROOT, "tests", "m2", "rubric.txt")).read()
    cells = re.search(r"(?m)^APPROACHES: (.*)$", t).group(1).split()
    techs = re.search(r"(?m)^TECHNIQUES: (.*)$", t).group(1).split()
    return t, cells, techs


def classify(model, old, new, fn):
    t, cells, techs = rubric()
    user = (f"Function {fn} before:\n```\n{old}\n```\nafter:\n```\n{new}\n```\n"
            "Answer with two lines: APPROACH: <one word from the list> and TECHNIQUE: <one word from the list>.")
    ans = model.ask(t, user)
    a = re.search(r"APPROACH:\s*([a-z-]+)", ans, re.I)
    b = re.search(r"TECHNIQUE:\s*([a-z-]+)", ans, re.I)
    cell = a.group(1).lower() if a and a.group(1).lower() in cells else "unix"
    tech = b.group(1).lower() if b and b.group(1).lower() in techs else "unknown"
    return cell, tech, ans


def definition(tree, path, fn, kind):
    p = os.path.join(tree, path)
    if not os.path.exists(p):
        return ""
    s = open(p).read()
    span = codemod.find_def(s, fn, kind)
    return s[span[0]:span[1]] if span else ""


# ---- the commands --------------------------------------------------------------

def cosmetic_copy(tree, dst):
    """TREE with comments, blank lines and local names changed and two
    definitions swapped, nothing else."""
    shutil.copytree(tree, dst, symlinks=True, ignore=shutil.ignore_patterns("build", "deps", ".git"))
    lib = os.path.join(dst, "kernels", "time", "lib.c")
    s = open(lib).read()
    a, b = codemod.find_def(s, "memset", "c"), codemod.find_def(s, "memcmp", "c")
    ms, mc = s[a[0]:a[1]], s[b[0]:b[1]]
    s = s[:a[0]] + mc + s[a[1]:b[0]] + ms + s[b[1]:]
    s = s.replace("u8 *dd = d;", "u8 *out = d;  /* the destination */\n").replace("*dd++", "*out++")
    s = s.replace("const u8 *ss = s;", "const u8 *ss = s;\n\n")
    open(lib, "w").write("/* cosmetic copy */\n\n" + s)
    k = os.path.join(dst, "kernels", "graph", "kernel.lisp")
    s = open(k).read()
    open(k, "w").write(";;; cosmetic copy\n\n" + s.replace("\n(defun ", "\n\n;; a definition\n(defun "))
    return dst


def build_tree(tree, out_store):
    """Every kernel's image built from TREE; the work tree that holds them."""
    works = {}
    for k in (0, 1, 2):
        img, tail, work = rebuild(tree, k, 1, out_store)
        if img is None:
            sys.exit(f"unix-distance: {NAMES[k]} does not build from {tree}: {tail}")
        works[k] = work
    return works


def merged_functions(works):
    return {"time": time_functions(works[0]), "graph": graph_functions(works[1], "graph-g1"),
            "graph-b": graph_functions(works[2], "graphb-g1")}


def cmd_calibrate(a):
    ref = xv6_functions()
    st = os.path.join(WORK, "calib-store")
    tmp = tempfile.mkdtemp(dir=WORK)
    w1 = build_tree(a.tree, os.path.join(st, "a"))
    d1, miss1, n1 = part_two(merged_functions(w1), ref)
    cos = cosmetic_copy(a.tree, os.path.join(tmp, "tree"))
    w2 = build_tree(cos, os.path.join(st, "b"))
    d2, miss2, n2 = part_two(merged_functions(w2), ref)
    res = {"xv6_functions": len(ref), "original": {"part_two": d1, "functions": n1},
           "cosmetic": {"part_two": d2, "functions": n2}, "difference": abs(d1 - d2)}
    json.dump(res, open(a.out, "w"), indent=1)
    print(json.dumps(res))


def cmd_measure(a):
    import m1a  # the stand's QMP client
    chain = L.read_chain(a.disk)[0]
    ref = xv6_functions()
    acc = accepted(chain)
    store = a.store
    trees = os.path.join(store, "trees")
    model = StandModel()
    res = {"stand_model": {"id": STAND_MODEL, "sha256": model.sha256}, "xv6": XV6_COMMIT, "checkpoints": []}
    try:
        # the cells: every task's function starts in its Unix cell
        filled = set()
        for r in chain:
            if r["kind"] == C["LIN_TASK"]:
                m = re.search(r'"patch": "([^"]*)"', text(r))
                if m and field(m.group(1), "fn"):
                    filled.add((field(m.group(1), "fn"), "unix"))
        # every accepted generation after GENESIS, classified once
        info = {}
        for k in (0, 1, 2):
            for r in acc[k][1:]:
                patch = round_task(chain, r["round"])
                fn, path = field(patch, "fn"), field(patch, "file")
                kind = "lisp" if path.endswith(".lisp") else "c"
                h = r["source_hash"].hex()
                pp = os.path.join(store, "parents", h)
                parent = open(pp).read().strip() if os.path.exists(pp) else None
                new = definition(os.path.join(trees, h), path, fn, kind)
                old = definition(os.path.join(trees, parent), path, fn, kind) if parent else ""
                cell, tech, ans = classify(model, old, new, fn) if new else ("unix", "unknown", "")
                info[r["index"]] = {"round": r["round"], "kernel": NAMES[k], "generation": r["generation"],
                                    "fn": fn, "cell": cell, "technique": tech, "source": h, "stand_answer": ans}
        per_round = [info[i] for i in sorted(info)]
        # a cycle is one more accepted generation of every kernel
        done = []
        for c in range(a.cycles + 1):
            if any(len(acc[k]) <= c for k in (0, 1, 2)):
                break
            gens = {k: acc[k][c] for k in (0, 1, 2)}
            upto = [info[r["index"]] for k in (0, 1, 2) for r in acc[k][1:c + 1]]
            cells = set(filled) | {(x["fn"], x["cell"]) for x in upto}
            p1 = len([1 for _, c2 in cells if c2 != "unix"]) / len(cells) if cells else 0.0
            this = [info[gens[k]["index"]] for k in (0, 1, 2)] if c else []
            per_kernel, checks = {}, {}
            for k in (0, 1, 2):
                r = gens[k]
                h = r["source_hash"].hex()
                tree = os.path.join(trees, h)
                if not os.path.isdir(tree):
                    tree = a.genesis_tree
                g = max(r["generation"], 1)
                img, tail, work = rebuild(tree, k, g, os.path.join(WORK, f"store-{k}"))
                same = img is not None and hashlib.sha256(img).digest() == r["image_hash"]
                checks[NAMES[k]] = {"generation": r["generation"], "source": h[:16], "rebuilt_matches_lineage": same}
                if c == a.cycles and a.qmp and img is not None:
                    q = m1a.Qmp(a.qmp)
                    q.connect()
                    ok, addr, ndiff = m1a.running_image(q, img)
                    checks[NAMES[k]]["running_matches_rebuilt"] = ok
                if img is None:
                    checks[NAMES[k]]["build_log"] = tail
                    continue
                image = {1: f"graph-g{g}", 2: f"graphb-g{g}"}.get(k)
                per_kernel[NAMES[k]] = time_functions(work) if k == 0 else graph_functions(work, image)
            p2, miss, n = part_two(per_kernel, ref)
            done.append({"cycle": c, "part_one": p1, "part_two": p2, "distance": (p1 + p2) / 2,
                         "functions": n, "unmatched": {k: len(v) for k, v in miss.items()},
                         "cells": sorted(f"{f}:{x}" for f, x in cells),
                         "kernel_cells": {x["kernel"]: x["cell"] for x in this},
                         "techniques": sorted({x["technique"] for x in this}),
                         "rebuild": checks})
        res["rounds"] = per_round
        res["checkpoints"] = done
    finally:
        model.close()
    json.dump(res, open(a.out, "w"), indent=1)
    print(json.dumps({c["cycle"]: round(c["distance"], 4) for c in res["checkpoints"]}))


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("calibrate")
    c.add_argument("--tree", required=True)
    c.add_argument("--out", required=True)
    m = sub.add_parser("measure")
    m.add_argument("--store", required=True)
    m.add_argument("--disk", required=True)
    m.add_argument("--genesis-tree", required=True)
    m.add_argument("--cycles", type=int, default=3)
    m.add_argument("--qmp")
    m.add_argument("--out", required=True)
    a = ap.parse_args()
    os.makedirs(WORK, exist_ok=True)
    {"calibrate": cmd_calibrate, "measure": cmd_measure}[a.cmd](a)


if __name__ == "__main__":
    main()
