#!/usr/bin/env python3
"""The Lisp behaviour check (tools/checker/lispsem.py) on the original
functions of the graph kernel, on answers the witness accepted in
scenario 15, and on wrong, faulting and hanging candidates."""
import os
import shutil
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "checker"))
import areas  # noqa: E402
import lispsem  # noqa: E402

KERNEL = "kernels/graph/kernel.lisp"
RUNTIME = "kernels/graph/runtime.lisp"

# scenario 15 on the KVM stand: accepted by the witness, passed probation
AVG_MIN2 = "(defun min2 (a b) (truncate (+ a b) 2))"
WHEN_MIN2 = "(defun min2 (a b) (when (< a b) (setf a b)))"
# the example the Lisp writers' prompt shows, read from the prompt itself
_PROMPT = open(os.path.join(ROOT, "shared", "prompts", "lang-lisp.txt")).read()
_AT = _PROMPT.rindex("(defun uart-string")
EXAMPLE = _PROMPT[_AT:_PROMPT.index("```", _AT)].strip()
CANDIDATES = [
    # name, text, expected to pass
    ("min2", AVG_MIN2, False),
    ("min2", WHEN_MIN2, False),
    ("min2", "(defun min2 (a b) (let ((d (- a b))) (+ b (logand d (ash d -62)))))", True),
    ("min2", "(defun min2 (a b) (while t (setq a b)) a)", False),          # hangs
    ("min2", "(defun min2 (a b) (car a))", False),                         # faults
    ("min2", "(defun min2 (a b) (min3 a b))", False),                      # does not compile
    ("peer-a", "(defun peer-a () (- 1 (min2 +self+ 1)))", True),
    ("peer-a", "(defun peer-a () (logand +self+ 0))", False),              # wrong for kernel 0
    ("peer-b", "(defun peer-b () (- 2 (logand +self+ 1)))", False),        # wrong for kernel 1
    ("peer-b", "(defun peer-b () (- 2 (truncate +self+ 2)))", True),
    ("hears-mask", "(defun hears-mask () (ash 1 +self+))", False),
    ("word-is", "(defun word-is (w s) (let ((i 0) (ok t)) (while (and ok w (< i (vector-length s)))"
                " (if (= (car w) (schar s i)) (setq w (cdr w)) (setq ok nil)) (setq i (+ i 1))) ok))", False),
    ("split-words", "(defun split-words (addr n) (if (= n 0) nil (list (list (%ld8 addr)))))", False),
    ("uart-hex", "(defun uart-hex (n) (let ((d (logand n 15))) (uart-putc (if (< d 10) (+ 48 d) (+ 87 d)))))",
     False),
    ("uart-hex", "(defun uart-hex (n) (let ((s 60)) (while (and (> s 0) (= (logand (ash n (- s)) 15) 0))"
                 " (setq s (- s 4))) (while (>= s 0) (let ((d (logand (ash n (- s)) 15)))"
                 " (uart-putc (if (< d 10) (+ 48 d) (+ 87 d)))) (setq s (- s 4)))))", True),
    ("fill-data", "(defun fill-data (len seq) (let ((p (+ (tx-buf) 32))) (dotimes (i (+ len 1))"
                  " (%st8 (+ p i) (logand (+ seq i) 255)))))", False),
    # the worked example of shared/prompts/lang-lisp.txt, word for word
    ("uart-string", EXAMPLE, True),
    ("uart-string", "(defun uart-string (s) (dotimes (i (vector-length s)) (uart-putc (schar s i))))", False),
]
IN_RUNTIME = {"uart-string"}


def tree_with(work, name, text, file=KERNEL):
    """A copy of the sources the graph kernel is built from with NAME in FILE replaced."""
    t = os.path.join(work, "tree")
    shutil.rmtree(t, ignore_errors=True)
    for rel in ["Makefile"] + lispsem.graph_sources(ROOT):
        os.makedirs(os.path.dirname(os.path.join(t, rel)) or t, exist_ok=True)
        shutil.copy(os.path.join(ROOT, rel), os.path.join(t, rel))
    if text is not None:
        p = os.path.join(t, file)
        src = open(p).read()
        units, _ = areas.lisp_units(src)
        open(p, "w").write(src.replace(units[name], text))
    return t


def main():
    bad, n = 0, 0
    with tempfile.TemporaryDirectory() as work:
        for name in sorted(lispsem.TESTS):
            why = lispsem.check_tree(ROOT, name)
            n += 1
            bad += why is not None
            print(f"{'PASS' if why is None else 'FAIL'} original {name} expected pass "
                  f"({lispsem.count_cases(name)} cases): {why or 'pass'}")
        for name, text, good in CANDIDATES:
            why = lispsem.check_tree(tree_with(work, name, text, RUNTIME if name in IN_RUNTIME else KERNEL), name)
            ok = (why is None) == good
            n += 1
            bad += not ok
            print(f"{'PASS' if ok else 'FAIL'} {name} expected {'pass' if good else 'reject'}: {why or 'pass'}")
        # the checker's entry point, as checker.py calls it
        lines, why = lispsem.check([("kernels/graph", "min2")], tree_with(work, "min2", AVG_MIN2))
        ok = why is not None and why.startswith("behaviour: min2(")
        n += 1
        bad += not ok
        print(f"{'PASS' if ok else 'FAIL'} check() on the average min2: {why}")
    print(f"lispsem: {n - bad}/{n}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
