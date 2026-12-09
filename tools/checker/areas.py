"""Invariant 8 of the design (section 6.7): the scope of a change matches its
task class.

The change between two source trees is classified by a deterministic parser:
every C file is cut into its top-level functions (a definition is a line that
starts a name followed by a parameter list, up to the matching closing
brace), every Lisp file into its top-level forms (defun, defasm, defmacro and
the other def- forms), and everything outside them into one unit per file.
A unit changed, added or removed is a changed unit.

A protected area is the closure of its root functions over the call graph:
a unit calls every other unit of the same kernel whose name appears in its
body. Changing any unit inside an area's closure, or any file under a
protected path, is a change to that protected area. The roots and paths come
from tools/checker/areas.json.
"""
import json
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
C_DEF = re.compile(r"^[A-Za-z_][\w \t\*]*?\b([A-Za-z_]\w*)\s*\([^;{]*\)\s*(\{|$)", re.M)
LISP_DEF = re.compile(r"\(\s*(def[a-z-]*|define-[a-z-]+)\s+([^\s()]+)", re.I)
C_KEYWORDS = {"if", "for", "while", "switch", "return", "sizeof", "do", "else"}


def load_areas(root=ROOT):
    with open(os.path.join(root, "tools", "checker", "areas.json")) as f:
        return json.load(f)


def c_units(text):
    units, rest, pos = {}, [], 0
    for m in C_DEF.finditer(text):
        if m.start() < pos or m.group(1) in C_KEYWORDS:
            continue
        brace = text.find("{", m.end(1))
        semi = text.find(";", m.end(1))
        if brace < 0 or 0 <= semi < brace:
            continue
        depth, i = 0, brace
        while i < len(text):
            if text[i] == "{":
                depth += 1
            elif text[i] == "}":
                depth -= 1
                if depth == 0:
                    break
            i += 1
        rest.append(text[pos:m.start()])
        units[m.group(1)] = text[m.start():i + 1]
        pos = i + 1
    rest.append(text[pos:])
    return units, "".join(rest)


def lisp_units(text):
    units, rest, pos, i, n = {}, [], 0, 0, len(text)
    while i < n:
        c = text[i]
        if c == ";":
            j = text.find("\n", i)
            i = n if j < 0 else j
        elif c == '"':
            i += 1
            while i < n and text[i] != '"':
                i += 2 if text[i] == "\\" else 1
            i += 1
        elif c == "(":
            start, depth = i, 0
            while i < n:
                c = text[i]
                if c == ";":
                    j = text.find("\n", i)
                    i = n if j < 0 else j
                    continue
                if c == '"':
                    i += 1
                    while i < n and text[i] != '"':
                        i += 2 if text[i] == "\\" else 1
                elif c == "#" and i + 1 < n and text[i + 1] == "\\":
                    i += 2
                elif c == "(":
                    depth += 1
                elif c == ")":
                    depth -= 1
                    if depth == 0:
                        break
                i += 1
            form = text[start:i + 1]
            m = LISP_DEF.match(form)
            if m:
                rest.append(text[pos:start])
                units[m.group(2).lower()] = form
                pos = i + 1
            i += 1
        else:
            i += 1
    rest.append(text[pos:])
    return units, "".join(rest)


def tree_units(tree, kernel_dirs):
    """{(kernel_dir, unit name): text} and {path: residue text} of a tree."""
    units, residue = {}, {}
    for kdir in kernel_dirs:
        base = os.path.join(tree, kdir)
        for dirpath, dirnames, files in os.walk(base):
            dirnames.sort()
            for f in sorted(files):
                p = os.path.join(dirpath, f)
                rel = os.path.relpath(p, tree)
                text = open(p, encoding="utf-8", errors="replace").read()
                if f.endswith((".c", ".h")):
                    u, r = c_units(text)
                elif f.endswith(".lisp"):
                    u, r = lisp_units(text)
                else:
                    u, r = {}, text
                for name, body in u.items():
                    units[(kdir, name)] = units.get((kdir, name), "") + body
                residue[rel] = r
    return units, residue


def closure(units, kdir, roots):
    names = {n for (k, n) in units if k == kdir}
    seen, todo = set(), [r.lower() if kdir.endswith("graph") else r for r in roots]
    while todo:
        n = todo.pop()
        if n in seen or n not in names:
            continue
        seen.add(n)
        body = units[(kdir, n)]
        for tok in set(re.findall(r"[A-Za-z_%+*][\w%+*-]*", body)):
            t = tok.lower() if kdir.endswith("graph") else tok
            if t in names and t not in seen:
                todo.append(t)
    return seen


def list_files(tree):
    out = []
    for dirpath, dirnames, files in os.walk(tree):
        dirnames.sort()
        for f in sorted(files):
            out.append(os.path.relpath(os.path.join(dirpath, f), tree))
    return sorted(out)


def classify(base, candidate, areas):
    """Changed units and files, and the protected areas they touch."""
    kdirs = sorted({k for a in areas["roots"].values() for k in a})
    bu, br = tree_units(base, kdirs)
    cu, cr = tree_units(candidate, kdirs)
    changed = sorted(k for k in set(bu) | set(cu) if bu.get(k) != cu.get(k))
    changed_residue = sorted(p for p in set(br) | set(cr) if br.get(p) != cr.get(p))
    files_b, files_c = set(list_files(base)), set(list_files(candidate))
    changed_files = sorted(p for p in files_b | files_c if p not in files_b or p not in files_c or
                           open(os.path.join(base, p), "rb").read() != open(os.path.join(candidate, p), "rb").read())
    touched = []
    for area, per_kernel in sorted(areas["roots"].items()):
        for kdir, roots in sorted(per_kernel.items()):
            protected = closure(bu, kdir, roots) | closure(cu, kdir, roots)
            for k, n in changed:
                if k == kdir and n in protected:
                    touched.append(f"{area}: {kdir} {n}")
    for p in changed_files:
        for prefix in areas["protected_files"]:
            if p == prefix or p.startswith(prefix):
                touched.append(f"protected path: {p}")
    return {"units": [f"{k} {n}" for k, n in changed], "residue": changed_residue, "files": changed_files,
            "protected": touched}
