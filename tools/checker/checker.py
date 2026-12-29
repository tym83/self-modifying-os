#!/usr/bin/env python3
"""The invariant checker of design section 6.7: a deterministic program, kept
outside every kernel, whose hash (tools/tree-hash.py over tools/checker/) is
recorded in the lineage with every CHECK record.

  checker.py inv2 IMAGE...
      invariant 2 on built images (rules in inv2.py).

  checker.py check --kernel K --base TREE --candidate TREE --image ELF
                   --task-class N --corpus DIR [--corpus DIR ...]
      the whole check of a candidate: first a self-test on the regression
      corpus (every entry must still get its recorded verdict, and no entry
      named in a corpus HISTORY file may be missing), then the invariants
      below. Prints one line per invariant and a final
      "verdict pass" or "verdict reject: <reason>"; exit status 0 or 1.

Invariants as they apply to images and sources at milestone 1:
  1  not checkable on an image: the stand has no IOMMU; every device has one
     owner in the partition table, which only the leader writes (invariant 3);
  2  inv2.py on the candidate image;
  3  the partition table is a protected area (inv 8): a candidate that changes
     the code writing it needs a task of a protected class;
  4  enforced by the lineage owner (spec section 9, DECISION rule), not here;
  5  the candidate tree contains no tests, the corpus lives outside it and its
     HISTORY never loses an entry;
  6, 7  no network and no models in the kernels at milestone 1: nothing to
     check in an image;
  8  areas.py: the change's protected areas against the task class;
  9  the shell's interaction rules (6.16) do not exist yet at milestone 1.

Besides the invariants, a changed function of a kernel's C library
(libsem.py), and a changed Lisp function of the graph kernel that the rounds'
tasks rewrite (lispsem.py, compiled by tools/lispc and run on the host), must
give the reference's results on their behaviour tests.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCE_TREE = ["Makefile", "boot", "kernels", "shared", "tools"]
sys.path.insert(0, HERE)
import areas as areas_mod  # noqa: E402
import inv2  # noqa: E402
import libsem  # noqa: E402
import lispsem  # noqa: E402


def corpus_entries(dirs):
    out = []
    for d in dirs:
        if not os.path.isdir(d):
            continue
        hist = os.path.join(d, "HISTORY")
        names = sorted(n for n in os.listdir(d) if os.path.isdir(os.path.join(d, n)))
        if os.path.exists(hist):
            for line in open(hist):
                n = line.strip()
                if n and n not in names:
                    return None, f"corpus entry {n} named in {hist} is missing (the corpus never shrinks)"
        for n in names:
            with open(os.path.join(d, n, "entry.json")) as f:
                e = json.load(f)
            e["dir"] = os.path.abspath(os.path.join(d, n))
            e["name"] = n
            out.append(e)
    return out, None


def run_entry(e, areas):
    """The verdict the checker gives one corpus entry: 'pass' or 'reject'."""
    if e["kind"] == "image":
        img = os.path.join(e["dir"], e["file"])
        return "reject" if inv2.check_image(img, areas) else "pass"
    if e["kind"] == "patch":
        base = e["base"] if os.path.isabs(e["base"]) else os.path.join(e["dir"], e["base"])
        with tempfile.TemporaryDirectory() as t:
            # only the source tree takes part: build outputs and dependencies
            # of a checkout are not part of any candidate
            src, cand = os.path.join(t, "b"), os.path.join(t, "c")
            for d in (src, cand):
                os.makedirs(d)
                parts = [p for p in SOURCE_TREE if os.path.exists(os.path.join(base, p))]
                tar = subprocess.run(["tar", "c", "--exclude=build", "--exclude=__pycache__", "-C", base] + parts,
                                     stdout=subprocess.PIPE, check=True).stdout
                subprocess.run(["tar", "x", "-C", d], input=tar, check=True)
            p = subprocess.run(["patch", "-s", "-p1", "-d", cand, "-i", os.path.join(e["dir"], e["file"])])
            if p.returncode:
                return "unappliable"
            c = areas_mod.classify(src, cand, areas)
        allowed = areas["task_classes"][str(e["task_class"])]["may_change_protected"]
        return "reject" if c["protected"] and not allowed else "pass"
    raise ValueError(f"unknown corpus entry kind {e['kind']}")


def check(args):
    areas = areas_mod.load_areas()
    lines = []

    def reject(reason):
        lines.append(f"verdict reject: {reason}")
        print("\n".join(lines))
        return 1

    entries, err = corpus_entries(args.corpus)
    if err:
        return reject(err)
    for e in entries:
        got = run_entry(e, areas)
        if got != e["expect"]:
            return reject(f"checker regression: corpus entry {e['name']} gives {got}, recorded {e['expect']}")
    lines.append(f"corpus ok entries={len(entries)}")
    lines.append("inv1 n/a: no IOMMU on the stand; device owners are part of the partition table (inv3)")
    p = inv2.check_image(args.image, areas)
    if p:
        lines.append("inv2 FAIL")
        return reject("invariant 2: " + p[0])
    lines.append("inv2 ok")
    files = areas_mod.list_files(args.candidate)
    tests = [f for f in files if f.startswith("tests/")]
    if tests:
        return reject(f"invariant 5: the candidate carries tests ({tests[0]})")
    lines.append("inv5 ok: no tests in the candidate, corpus outside it")
    c = areas_mod.classify(args.base, args.candidate, areas)
    lines.append("change units=" + (",".join(c["units"]) or "-") + " files=" + (",".join(c["files"]) or "-"))
    cls = areas["task_classes"].get(str(args.task_class))
    if cls is None:
        return reject(f"invariant 8: unknown task class {args.task_class}")
    if c["protected"] and not cls["may_change_protected"]:
        return reject(f"invariant 8: task class {args.task_class} ({cls['name']}) may not change "
                      f"the protected area {c['protected'][0]}")
    lines.append("inv3 ok" + (" (protected, task class allows)" if c["protected"] else ""))
    lines.append("inv8 ok" + ("" if not c["protected"] else " " + "; ".join(c["protected"])))
    changed = [tuple(u.split(" ", 1)) for u in c["units"]]
    kdirs = sorted({k for a in areas["roots"].values() for k in a} | set(libsem.LIBRARIES))
    lib_lines, why = libsem.check(changed, areas_mod.tree_units(args.candidate, kdirs)[0])
    lines += lib_lines
    if why:
        return reject(why)
    lisp_lines, why = lispsem.check(changed, args.candidate)
    lines += lisp_lines
    if why:
        return reject(why)
    lines.append("inv4 enforced by the lineage owner; inv6 inv7 inv9 n/a at milestone 1")
    lines.append("verdict pass")
    print("\n".join(lines))
    return 0


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "inv2":
        sys.exit(inv2.main(sys.argv[2:]))
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("check")
    c.add_argument("--kernel", required=True)
    c.add_argument("--base", required=True)
    c.add_argument("--candidate", required=True)
    c.add_argument("--image", required=True)
    c.add_argument("--task-class", type=int, required=True)
    c.add_argument("--corpus", action="append", default=[])
    a = ap.parse_args()
    sys.exit(check(a))


if __name__ == "__main__":
    main()
