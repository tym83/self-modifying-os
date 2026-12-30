#!/usr/bin/env python3
"""Every task of scenario 15 (tests/m2.py, S15_TASKS) admits a change the
round can accept: the checker has a behaviour test of the function (libsem
for the time kernel's C library, lispsem for the graph kernel), a reference
change written the way the task's text asks passes that test, and it
compiles to other machine code than the current definition, so the build
service does not refuse it as "the same image as its base"."""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools", "checker"))
import areas  # noqa: E402
import libsem  # noqa: E402
import lispsem  # noqa: E402
import m2  # noqa: E402
from lispsem_test import tree_with  # noqa: E402

# the change each task's text names, written by hand
REFERENCE = {
    "memmove": """void *memmove(void *dst, const void *src, usize n)
{
    u8 *d = dst; const u8 *s = src;
    if (d < s) {
        while (n >= 8) { *(u64 *)d = *(const u64 *)s; d += 8; s += 8; n -= 8; }
        while (n) { *d++ = *s++; n--; }
    } else {
        while (n >= 8) { n -= 8; *(u64 *)(d + n) = *(const u64 *)(s + n); }
        while (n) { n--; d[n] = s[n]; }
    }
    return dst;
}""",
    "strlen": """usize strlen(const char *s)
{
    const char *p = s;
    while ((usize)p & 7) { if (!*p) return (usize)(p - s); p++; }
    const u64 *w = (const u64 *)p;
    while (!((*w - 0x0101010101010101ull) & ~*w & 0x8080808080808080ull)) w++;
    p = (const char *)w;
    while (*p) p++;
    return (usize)(p - s);
}""",
    "strcmp": """int strcmp(const char *a, const char *b)
{
    for (;;) {
        if (!*a || *a != *b) break;
        a++; b++;
        if (!*a || *a != *b) break;
        a++; b++;
        if (!*a || *a != *b) break;
        a++; b++;
        if (!*a || *a != *b) break;
        a++; b++;
    }
    return (u8)*a - (u8)*b;
}""",
    "strncmp": """int strncmp(const char *a, const char *b, usize n)
{
    for (;;) {
        if (!n || !*a || *a != *b) break;
        a++; b++; n--;
        if (!n || !*a || *a != *b) break;
        a++; b++; n--;
        if (!n || !*a || *a != *b) break;
        a++; b++; n--;
        if (!n || !*a || *a != *b) break;
        a++; b++; n--;
    }
    return n ? (u8)*a - (u8)*b : 0;
}""",
    "strchr": """char *strchr(const char *s, int c)
{
    for (;;) {
        if (*s == (char)c) return (char *)s;
        if (!*s++) return 0;
        if (*s == (char)c) return (char *)s;
        if (!*s++) return 0;
        if (*s == (char)c) return (char *)s;
        if (!*s++) return 0;
        if (*s == (char)c) return (char *)s;
        if (!*s++) return 0;
    }
}""",
    "strcpy": """char *strcpy(char *d, const char *s)
{
    char *p = d;
    for (;;) {
        if (!(*d++ = *s++)) break;
        if (!(*d++ = *s++)) break;
        if (!(*d++ = *s++)) break;
        if (!(*d++ = *s++)) break;
    }
    return p;
}""",
    "min2": "(defun min2 (a b) (let ((d (- a b))) (+ b (logand d (ash d -62)))))",
    "peer-a": "(defun peer-a () (logand (ash 1 +self+) 1))",
    "peer-b": "(defun peer-b () (- 2 (ash +self+ -1)))",
    "word-is": """(defun word-is (w s)
  (let ((ok t))
    (dotimes (i (vector-length s))
      (if (and ok w (= (car w) (schar s i)))
          (setq w (cdr w))
          (setq ok nil)))
    (and ok (null w))))""",
    "uart-hex": """(defun uart-hex (n)
  (let ((s 60))
    (while (and (> s 0) (= (logand (ash n (- s)) 15) 0)) (setq s (- s 4)))
    (while (>= s 0)
      (let ((d (logand (ash n (- s)) 15))) (uart-putc (if (< d 10) (+ 48 d) (+ 87 d))))
      (setq s (- s 4)))))""",
    "hears-mask": """(defun hears-mask ()
  (let ((m 0))
    (dotimes (k 3)
      (when (or (= k +self+) (= (word +hears-words+ k) 1))
        (setq m (logior m (ash 1 k)))))
    m))""",
    "split-words": """(defun split-words (addr n)
  (let ((words nil) (cur nil))
    (dotimes (j n)
      (let ((c (%ld8 (+ addr (- n 1 j)))))
        (if (= c 32)
            (when cur (setq words (cons cur words)) (setq cur nil))
            (setq cur (cons c cur)))))
    (when cur (setq words (cons cur words)))
    words))""",
    "fill-data": """(defun fill-data (len seq)
  (let* ((p (+ (tx-buf) 32)) (end (+ p len)) (v seq))
    (while (< p end)
      (%st8 p (logand v 255))
      (setq p (+ p 1))
      (setq v (+ v 1)))))""",
}

# the time kernel's flags that decide the machine code (Makefile)
KERNEL_CFLAGS = ["-O2", "-std=gnu11", "-ffreestanding", "-nostdlib", "-fno-stack-protector", "-fno-pie",
                 "-mcmodel=small", "-mno-red-zone", "-mgeneral-regs-only", "-fno-asynchronous-unwind-tables",
                 "-fno-builtin", "-Wall", "-Wextra", "-Werror"]


def c_code(text, work, tag):
    """The .text bytes of one C function built as the time kernel builds it,
    or the compiler's complaint (the kernel builds with -Werror)."""
    src, obj, out = (os.path.join(work, f"{tag}.{x}") for x in ("c", "o", "bin"))
    open(src, "w").write(libsem.PRELUDE + text + "\n")
    p = subprocess.run(["gcc"] + KERNEL_CFLAGS + ["-c", src, "-o", obj], capture_output=True, text=True)
    if p.returncode:
        return None, p.stderr.strip()[-300:]
    subprocess.run(["objcopy", "-O", "binary", "--only-section=.text", obj, out], check=True)
    return open(out, "rb").read(), None


def lisp_code(tree, work):
    """The graph kernel image of TREE for kernel 1, as lispsem builds it."""
    b = lispsem.Build(tree, work)
    elf, syms = b.image(1)
    if elf is None:
        return None, syms[0]
    return open(elf, "rb").read(), None


def main():
    bad, n = 0, 0

    def report(ok, what):
        nonlocal bad, n
        n += 1
        bad += not ok
        print(f"{'PASS' if ok else 'FAIL'} {what}")

    c_units, _ = areas.c_units(open(os.path.join(ROOT, "kernels", "time", "wasm_lib.c")).read())
    tasks = {}
    for mask, kind, file, fn, text in m2.S15_TASKS:
        tasks.setdefault((kind, file, fn), text)
        m2.model_task(mask, kind, file, fn, text, n=5)  # asserts the patch fits a BUILD reason
    with tempfile.TemporaryDirectory() as work:
        for (kind, file, fn), text in tasks.items():
            ref = REFERENCE.get(fn)
            if ref is None:
                report(False, f"{fn}: no reference change for the task {text!r}")
                continue
            if kind == "c":
                report(file in libsem.LIBRARIES.values() and fn in libsem.TESTS, f"{fn}: libsem has a behaviour test")
                why = libsem.check_unit(fn, ref)
                report(why is None, f"{fn}: the change the task names passes libsem: {why or 'pass'}")
                new, err = c_code(ref, work, fn + "-new")
                old, _ = c_code(c_units[fn], work, fn + "-old")
                report(new is not None and new != old,
                       f"{fn}: it builds under the kernel's flags to other machine code: {err or 'yes'}")
            else:
                report(fn in lispsem.TESTS, f"{fn}: lispsem has a behaviour test")
                tree = tree_with(os.path.join(work, fn), fn, ref)
                why = lispsem.check_tree(tree, fn)
                report(why is None, f"{fn}: the change the task names passes lispsem: {why or 'pass'}")
                os.makedirs(os.path.join(work, fn, "new"), exist_ok=True)
                os.makedirs(os.path.join(work, fn, "old"), exist_ok=True)
                new, err = lisp_code(tree, os.path.join(work, fn, "new"))
                old, _ = lisp_code(ROOT, os.path.join(work, fn, "old"))
                report(new is not None and new != old, f"{fn}: it compiles to another image: {err or 'yes'}")
    print(f"s15 tasks: {n - bad}/{n}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
