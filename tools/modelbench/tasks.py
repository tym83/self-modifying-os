"""The fixed task set of the model measurement (docs/models.md).

Twenty small tasks of the kind a round asks for, taken from this repository:
C functions in the time kernel, Lisp functions in the graph kernel, Amae
rituals (one inside the protocol) and unified diffs. Every task is scored by
a program (score.py): the answer is applied to a clean tree, the affected
kernel or module is built, and the task's own test is run.

Fields:
  id       task name
  kind     c | lisp | amae | diff
  file     the file the answer changes
  mode     function (C), defun (Lisp), ritual (Amae), diff (unified diff)
  name     the function or ritual the answer must define (not for diff)
  show     functions or rituals of `file` shown to the model as context
  ask      the request itself
  build    what to build: time | graph | protocol | none
  test     the test: a driver in tests/ and how to run it
  must     (optional) a pattern the changed function must contain, for tasks
           whose test the unchanged function would pass as well
"""

C_PRE = (
    "You are changing the time kernel of a research operating system. It is freestanding "
    "C11 built with gcc -ffreestanding -nostdlib -mgeneral-regs-only: no libc, no floating "
    "point. Types: u8 u16 u32 u64 (unsigned), i32 i64, usize (64-bit). The kernel provides "
    "memcpy, memset, memcmp, spin_lock(volatile u32 *), spin_unlock(volatile u32 *), "
    "panic(const char *) and kprintf. Do not include headers.")

LISP_PRE = (
    "You are changing the graph kernel of a research operating system. It is written in a "
    "small subset of Common Lisp compiled straight to x86-64. Values are fixnums, conses, "
    "simple vectors and NIL/T. The only forms are: defun, defconstant, quote, progn, if, "
    "when, unless, cond, and, or, not, null, let, let*, setq, setf, incf, decf, "
    "(while TEST BODY...), (dotimes (i n) BODY...), list, cons, car, cdr, rplaca, rplacd, "
    "consp, make-vector, svref, vector-length, + - * truncate rem, logand logior logxor "
    "lognot ash, = /= < > <= >=, zerop, and calls of other defuns (recursion is allowed). "
    "There is no loop, no return, no labels, no lambda, no strings.")

AMAE_PRE = """You are writing Amae, a small language where programs are souls that \
talk to each other. Rules you need:
- A program starts with the line: written by "selfos"
- Every declaration starts with a header line and ends with a line that is only `end`.
- `ritual NAME a, b` declares a subroutine with parameters a and b. Inside it:
  `let x = e` (or `x = e`) stores a value; `give back e` returns e;
  `if e` ... `else` ... `end`; `while e` ... `end` (no for loop).
- Values: whole numbers, strings "text", lists [1, 2, 3] (items counted from 1: xs[1] is
  the first), maps {"k": 1}. `length of xs` is the number of items. `put e into xs`
  appends. `+ - * / %` on numbers, `+` also joins strings and lists.
  Comparisons `== != < <= > >=` give 1 or 0; `and`, `or`, `not`. There are no booleans.
- The operand after `of` must be a name, a literal or something in parentheses:
  write `length of (xs)` or `length of xs`, never `length of xs + 1`.
- A ritual is called as `perform NAME with a, b into result`.
Example:
ritual largest xs
    let best = xs[1]
    let i = 2
    while i <= length of xs
        if xs[i] > best
            best = xs[i]
        end
        i = i + 1
    end
    give back best
end"""

DIFF_PRE = (
    "Answer with a unified diff (git format: --- a/PATH, +++ b/PATH, @@ hunk headers, "
    "unchanged context lines starting with a space) that applies to the file with patch -p1. "
    "Only the diff, in one ```diff block.")

TASKS = [
    # ---- C, time kernel
    dict(id="c-memcpy-words", kind="c", file="kernels/time/lib.c", mode="function", name="memcpy",
         show=["memcpy"], build="time", test="c:memcpy", must=r"u64",
         ask="Rewrite memcpy so that when both d and s are 8-byte aligned it copies 8 bytes (u64) at "
             "a time while at least 8 bytes remain, then copies the rest byte by byte. It returns d "
             "and gives the same result as before for any two non-overlapping buffers."),
    dict(id="c-crc32c-table", kind="c", file="kernels/time/lib.c", mode="function", name="crc32c",
         show=["crc32c"], build="time", test="c:crc32c", must=r"\[\s*256\s*\]",
         ask="Rewrite crc32c to be table-driven: a static u32 table of 256 entries, filled on the "
             "first call, and one table lookup per byte. Results must stay exactly the same, "
             "including when a CRC is continued over several calls."),
    dict(id="c-pages-largest-run", kind="c", file="kernels/time/pages.c", mode="function",
         name="pages_largest_free_run", show=["page_alloc"], build="time", test="c:largest",
         ask="Add a function `u32 pages_largest_free_run(void)` that returns the length, in pages, "
             "of the longest run of free pages (entries with runs[i] == 0) among the first "
             "page_count entries of runs[]. It holds pages_lock while it reads."),
    dict(id="c-parse-hex", kind="c", file="kernels/time/lib.c", mode="function", name="parse_hex",
         show=["hex32"], build="time", test="c:parsehex",
         ask="Add a function `int parse_hex(const char *s, u64 *out)` that parses a hexadecimal "
             "number (digits 0-9, a-f, A-F, with an optional 0x prefix) that ends at the NUL. On "
             "success it stores the value in *out and returns 0. It returns -1 for an empty "
             "string, a prefix with no digits, any other character, or more than 16 digits."),
    dict(id="c-pages-best-fit", kind="c", file="kernels/time/pages.c", mode="function",
         name="page_alloc", show=["page_alloc", "page_free"], build="time", test="c:bestfit",
         ask="Rewrite page_alloc to use best fit: scan all free runs and allocate at the start of "
             "the smallest free run that is at least n pages long (the lowest such run if several "
             "have the same length). Keep everything else: n == 0 or n > page_count returns 0, "
             "the lock, runs[first] = n and 0xffffffff for the other pages, pages_used, and "
             "zeroing the pages."),
    dict(id="c-ticks-to-us", kind="c", file="kernels/time/lib.c", mode="function",
         name="ticks_to_us", show=["crc32c"], build="time", test="c:ticks",
         ask="Add a function `u64 ticks_to_us(u64 ticks, u64 hz)` that converts ticks of a clock "
             "running at hz ticks per second to microseconds, rounded down. It must be exact for "
             "every ticks below 2^63 and hz from 1 to 10^10 whenever the result fits in 64 bits, "
             "without 128-bit types and without floating point."),
    # ---- Lisp, graph kernel
    dict(id="lisp-bit-count", kind="lisp", file="kernels/graph/kernel.lisp", mode="defun",
         name="bit-count", show=["total-gcs"], build="graph", test="lisp:bitcount",
         ask="Add a function (bit-count n) that returns the number of 1 bits in the non-negative "
             "fixnum n."),
    dict(id="lisp-list-reverse", kind="lisp", file="kernels/graph/kernel.lisp", mode="defun",
         name="list-reverse", show=["apply-actions"], build="graph", test="lisp:reverse",
         ask="Add a function (list-reverse l) that returns a new list with the elements of l in "
             "reverse order. It must not change l."),
    dict(id="lisp-pages-for", kind="lisp", file="kernels/graph/pages.lisp", mode="defun",
         name="pages-for", show=["page-alloc"], build="graph", test="lisp:pagesfor",
         ask="Add a function (pages-for bytes) that returns how many 4096-byte pages are needed to "
             "hold bytes bytes (0 for 0)."),
    dict(id="lisp-alist-get", kind="lisp", file="kernels/graph/kernel.lisp", mode="defun",
         name="alist-get", show=["apply-actions"], build="graph", test="lisp:alist",
         ask="Add a function (alist-get key alist default) where alist is a list of conses "
             "(key . value) with fixnum keys. It returns the value of the first cons whose key "
             "is = to key, or default if there is none."),
    dict(id="lisp-insert-sorted", kind="lisp", file="kernels/graph/kernel.lisp", mode="defun",
         name="insert-sorted", show=["apply-actions"], build="graph", test="lisp:insert",
         ask="Add a function (insert-sorted x l) where l is a list of fixnums in ascending order. "
             "It returns a new ascending list that also contains x, and does not change l."),
    # ---- Amae
    dict(id="amae-clamp", kind="amae", file=None, mode="ritual", name="clamp", show=[],
         build="none", test="amae:clamp",
         ask="Write a ritual `clamp x, lo, hi` that gives back lo if x < lo, hi if x > hi, and x "
             "otherwise."),
    dict(id="amae-sum", kind="amae", file=None, mode="ritual", name="sum_of", show=[],
         build="none", test="amae:sum",
         ask="Write a ritual `sum_of xs` that gives back the sum of the numbers in the list xs "
             "(0 for an empty list)."),
    dict(id="amae-count-accepts", kind="amae", file=None, mode="ritual", name="count_accepts",
         show=[], build="none", test="amae:count",
         ask="Write a ritual `count_accepts votes` where votes is a list of strings. It gives back "
             "how many items are exactly \"accept\"."),
    dict(id="amae-quorum-protocol", kind="amae", file="protocol/protocol.amae", mode="ritual",
         name="quorum", show=["task_fits"], build="protocol", test="amae:quorum",
         ask="Add a ritual `quorum votes` to the kernel protocol. votes is a list of strings, one "
             "per voting kernel. It gives back 1 when at least two items are \"accept\" and no item "
             "is \"veto\", and 0 otherwise."),
    # ---- unified diffs
    dict(id="diff-memset-words", kind="diff", file="kernels/time/lib.c", mode="diff", name="memset",
         show=["memset"], build="time", test="c:memset", must=r"u64",
         ask="Change memset so that when d is 8-byte aligned it fills 8 bytes (u64) at a time while "
             "at least 8 bytes remain, then the rest byte by byte. The result must not change."),
    dict(id="diff-page-alloc-limit", kind="diff", file="kernels/time/pages.c", mode="diff",
         name="page_alloc", show=["page_alloc"], build="time", test="c:alloclimit",
         ask="Change page_alloc so that it also returns 0, without taking the lock, when n is "
             "larger than 4096."),
    dict(id="diff-lisp-clamp", kind="diff", file="kernels/graph/pages.lisp", mode="diff",
         name="clamp", show=["pages-unlock", "page-free"], build="graph", test="lisp:clamp",
         ask="Add a new function (clamp x lo hi) after page-free that returns lo if x < lo, hi if "
             "x > hi, and x otherwise."),
    dict(id="diff-protocol-twice", kind="diff", file="protocol/protocol.amae", mode="diff",
         name="twice", show=["task_fits"], build="protocol", test="amae:twice",
         ask="Add a new ritual `twice x` right after the ritual task_fits. It gives back x * 2."),
    dict(id="diff-makefile-flag", kind="diff", file="Makefile", mode="diff", name=None,
         show=["@TIME_CFLAGS"], build="time", test="make:aliasing",
         ask="Add the flag -fno-strict-aliasing to TIME_CFLAGS (the flags of the time kernel), at "
             "the end of its first line."),
]
