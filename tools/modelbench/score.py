#!/usr/bin/env python3
"""Score a model's answers to the tasks of tasks.py.

  score.py --src TREE --answers DIR [--work DIR]

For every task: a fresh copy of the built tree TREE, the answer applied
(applies), the affected kernel or module built (builds), and the task's test
run (passes). A test only counts when the answer applied and built. Writes
DIR/score.json.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import code as codemod  # noqa: E402
from run import lang_of  # noqa: E402
from tasks import TASKS  # noqa: E402

TESTS = os.path.join(HERE, "tests")
COPY = ["Makefile", "boot", "kernels", "shared", "tools", "protocol", "build"]


def sh(cmd, cwd, timeout=900):
    p = subprocess.run(cmd, cwd=cwd, shell=True, capture_output=True, text=True, timeout=timeout,
                       executable="/bin/bash")
    return p.returncode, (p.stdout + p.stderr)[-3000:]


def fresh(src, work):
    if os.path.exists(work):
        shutil.rmtree(work)
    os.makedirs(work)
    for part in COPY:
        s = os.path.join(src, part)
        if os.path.isdir(s):
            shutil.copytree(s, os.path.join(work, part), symlinks=True)
        elif os.path.exists(s):
            shutil.copy2(s, os.path.join(work, part))
    os.symlink(os.path.join(src, "deps"), os.path.join(work, "deps"))


def amae_program(rituals, test_body):
    body = "\n".join("    " + ln for ln in test_body.strip("\n").split("\n"))
    return f'written by "selfos"\n\n{rituals}\nsoul tester\n{body}\nend\n'


def run_amae(tree, prog, name):
    d = os.path.join(tree, "build", "mb-" + name)
    os.makedirs(d, exist_ok=True)
    open(os.path.join(d, "p.amae"), "w").write(prog)
    tc = os.path.join(tree, "build", "protocol", "tc-core")
    rt = os.path.join(tree, "deps", "amae", "runtime")
    rc, out = sh(f"env AMAE_CLOCK=1700000000 AMAE_HISTORY=$PWD/h.json AMAE_MEMORY=$PWD/m.json {tc} < p.amae > p.c "
                 f"2> err.txt; test ! -s err.txt || {{ cat err.txt; exit 1; }}", d)
    if rc:
        return rc, out
    rc, out = sh(f"cc -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -O1 -w -I{rt} p.c {rt}/amae.c -o p -lm", d)
    if rc:
        return rc, out
    return sh("timeout 20 ./p --deterministic", d)


def test(t, tree, block, lang):
    kind, what = t["test"].split(":")
    if kind == "c":
        # the function as it stands in the patched file, or the answer's block
        text = open(os.path.join(tree, t["file"])).read()
        if t["mode"] == "diff":
            r = codemod.find_def(text, t["name"], "c")
            if not r:
                return 1, f"{t['name']} not found after the patch"
            fn = text[r[0]: r[1]] + "\n"
        else:
            fn = block
            fn = re.sub(r"(?m)^\s*(static\s+)?(volatile\s+)?(u32|u64)\s+(runs|page_base|page_count|pages_used|"
                        r"pages_lock)\b[^;]*;\n", "", fn)
        if t.get("must") and not re.search(t["must"], fn):
            return 1, "the function is not changed as the task asks"
        p = os.path.join(tree, "build", "mb-fn.c")
        open(p, "w").write(fn)
        rc, out = sh(f"gcc -std=gnu11 -O1 -w -fno-builtin -I{TESTS} -DFN='\"{p}\"' {TESTS}/{what}.c -o build/mb-test "
                     f"&& timeout 20 build/mb-test", tree)
        return rc, out
    if kind == "lisp":
        if t["mode"] == "diff":
            text = open(os.path.join(tree, t["file"])).read()
            r = codemod.find_def(text, t["name"], "lisp")
            if not r:
                return 1, f"{t['name']} not found after the patch"
            fn = text[r[0]: r[1]] + "\n"
        else:
            fn = block
        p = os.path.join(tree, "build", "mb-fn.lisp")
        open(p, "w").write("(in-package :lk)\n" + fn)
        return sh(f"timeout 60 sbcl --script /dev/stdin <<'EOF'\n(load \"{TESTS}/shim.lisp\")\n"
                  f"(handler-case (progn (load \"{p}\") (load \"{TESTS}/{what}.lisp\"))\n"
                  f"  (error (e) (format *error-output* \"~a~%\" e) (sb-ext:exit :code 1 :abort t)))\nEOF", tree)
    if kind == "amae":
        spec, want = open(os.path.join(TESTS, what + ".amae-test")).read().split("---\n")
        if t["file"]:
            text = open(os.path.join(tree, t["file"])).read()
            r = codemod.find_def(text, t["name"], "amae")
            if not r:
                return 1, f"{t['name']} not found after the patch"
            rituals = text[r[0]: r[1]] + "\n"
        else:
            rituals = block
        rc, out = run_amae(tree, amae_program(rituals, spec), what)
        got = [ln for ln in out.split("\n") if ln.startswith("T: ")]
        if got != want.strip("\n").split("\n"):
            return 1, out
        return 0, out
    if kind == "make":
        return sh("make -n -B build/time/lib.o | grep -q -- -fno-strict-aliasing", tree)
    raise ValueError(t["test"])


def build(t, tree):
    if t["build"] == "time":
        return sh("make build/time.elf", tree)
    if t["build"] == "graph":
        return sh("make build/graph-g1.elf", tree)
    if t["build"] == "protocol":
        return sh("sh tools/build-protocol.sh build/protocol.wasm && python3 tools/check-protocol-wasm.py "
                  "build/protocol.wasm", tree)
    return 0, ""


def apply(t, tree, answer, lang):
    """Apply an answer; returns (ok, block, message)."""
    if t["mode"] == "diff":
        block = codemod.code_block(answer, ("diff", "patch"))
        p = os.path.join(tree, "build", "mb.diff")
        open(p, "w").write(block if block.endswith("\n") else block + "\n")
        rc, out = sh(f"git apply --recount --unidiff-zero -p1 {p}", tree)
        if rc:
            rc, out = sh(f"patch -p1 -F2 --no-backup-if-mismatch < {p}", tree)
        return rc == 0, block, out
    block = codemod.clean_block(codemod.code_block(answer, (lang,)), lang)
    if t["name"] not in codemod.defined_names(block, lang):
        return False, block, f"the answer does not define {t['name']}"
    if t["file"]:
        path = os.path.join(tree, t["file"])
        text = open(path).read()
        # helpers the block defines again replace the file's own
        names = codemod.defined_names(block, lang)
        for n in names:
            if n != t["name"] and codemod.find_def(text, n, lang):
                r = codemod.find_def(text, n, lang)
                text = text[: r[0]] + text[r[1]:]
        text = codemod.put_def(text, t["name"], block, lang)
        open(path, "w").write(text)
    return True, block, ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", required=True)
    ap.add_argument("--answers", required=True)
    ap.add_argument("--work", default="/dev/shm/modelbench")
    a = ap.parse_args()
    res = {}
    for t in TASKS:
        lang = lang_of(t)
        answer = open(os.path.join(a.answers, t["id"] + ".txt")).read()
        tree = os.path.join(a.work, t["id"])
        fresh(a.src, tree)
        r = dict(applies=False, builds=False, passes=False, note="")
        ok, block, msg = apply(t, tree, answer, lang)
        r["applies"] = ok
        if ok:
            rc, out = build(t, tree)
            r["builds"] = rc == 0
            if rc:
                msg = out
            else:
                rc, out = test(t, tree, block, lang)
                r["passes"] = rc == 0
                if rc:
                    msg = out
        r["note"] = msg[-600:]
        res[t["id"]] = r
        print(t["id"], r["applies"], r["builds"], r["passes"], flush=True)
        shutil.rmtree(tree, ignore_errors=True)
    total = {k: sum(1 for v in res.values() if v[k]) for k in ("applies", "builds", "passes")}
    json.dump(dict(total=total, tasks=res), open(os.path.join(a.answers, "score.json"), "w"), indent=1)
    print("TOTAL", total)


if __name__ == "__main__":
    main()
