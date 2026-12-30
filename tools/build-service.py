#!/usr/bin/env python3
"""The milestone-1 build service (shared/spec.md section 11).

THIS IS THE MILESTONE-1 BUILD PATH. The compilers do not run inside the
kernels yet; the in-kernel compiler replaces this service, and the build
mailbox goes with it.

The service runs on the stand next to QEMU and sees the guest RAM through the
shared memory backend file, the way a device sees its registers and DMA area.
Kernel k's mailbox is at BUILD_BASE + k * BUILD_STRIDE. Every kernel has its
own builder: a directory with its own copy of the pinned toolchain (gcc and
its cc1, binutils, SBCL with its core) and its own work tree, and every
request runs as a separate process of that builder. The author's and the
witness's builds are therefore independent processes with independent
toolchain copies; tool_hash names the builder.

  build-service.py --ram FILE --store DIR [--image FILE ...]

The store keeps source trees by source hash (tools/tree-hash.py), candidate
parents, images by SHA-256, the builders and the regression corpus of every
candidate the checker rejected.
"""
import argparse
import hashlib
import json
import mmap
import os
import re
import shutil
import struct
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from selfos_spec import C, offset, pack, unpack  # noqa: E402

SOURCE_TREE = ["Makefile", "boot", "kernels", "shared", "tools"]
KERNEL_NAMES = {0: "time", 1: "graph", 2: "graphb"}
TOOLS = ["gcc", "as", "ld", "ar", "ranlib", "objcopy", "sbcl"]


sys.path.insert(0, os.path.join(ROOT, "tools", "modelbench"))
import code as codemod  # noqa: E402  (the definition rules of the measurement)


def lang_of_path(path):
    return {".c": "c", ".h": "c", ".lisp": "lisp", ".amae": "amae"}[os.path.splitext(path)[1]]


def tree_hash(root):
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import importlib.util
    spec = importlib.util.spec_from_file_location("tree_hash", os.path.join(ROOT, "tools", "tree-hash.py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m.tree_hash(root, SOURCE_TREE)


def log(msg):
    print(f"[{time.strftime('%H:%M:%S')}] {msg}", flush=True)


def copy_tree(src, dst):
    os.makedirs(dst, exist_ok=True)
    for part in SOURCE_TREE:
        s = os.path.join(src, part)
        if os.path.isdir(s):
            shutil.copytree(s, os.path.join(dst, part), ignore=shutil.ignore_patterns("build", "__pycache__"),
                            dirs_exist_ok=True)
        else:
            shutil.copy2(s, os.path.join(dst, part))


class Store:
    def __init__(self, path):
        self.path = path
        for d in ("trees", "parents", "images", "corpus"):
            os.makedirs(os.path.join(path, d), exist_ok=True)
        self.lock = threading.Lock()

    def tree(self, h):
        return os.path.join(self.path, "trees", h)

    def put_tree(self, src):
        h = tree_hash(src)
        with self.lock:
            if not os.path.isdir(self.tree(h)):
                tmp = self.tree(h) + ".tmp"
                shutil.rmtree(tmp, ignore_errors=True)
                copy_tree(src, tmp)
                os.rename(tmp, self.tree(h))
        return h

    def put_image(self, data):
        h = hashlib.sha256(data).hexdigest()
        p = os.path.join(self.path, "images", h)
        if not os.path.exists(p):
            with open(p + ".tmp", "wb") as f:
                f.write(data)
            os.rename(p + ".tmp", p)
        return h

    def image(self, h):
        p = os.path.join(self.path, "images", h)
        return open(p, "rb").read() if os.path.exists(p) else None

    def set_parent(self, child, parent):
        open(os.path.join(self.path, "parents", child), "w").write(parent)

    def parent(self, child):
        p = os.path.join(self.path, "parents", child)
        return open(p).read().strip() if os.path.exists(p) else None


class Builder:
    """One kernel's builder: own toolchain copy, own work tree, own processes."""

    def __init__(self, store, kernel):
        self.kernel = kernel
        self.dir = os.path.join(store.path, f"builder-{KERNEL_NAMES[kernel]}")
        self.bin = os.path.join(self.dir, "toolchain", "bin")
        self.work = os.path.join(self.dir, "work")
        self.sbcl_home = os.path.join(self.dir, "toolchain", "lib", "sbcl")
        self.last_log = ""
        self.install()
        self.tool_hash = self.manifest_hash()

    def install(self):
        """Copy the toolchain into a directory of this process and rename it
        into place: a service started while another is still copying (the
        tests restart the service right after boot) must neither see nor
        trip over a half-made copy."""
        final = os.path.join(self.dir, "toolchain")
        if os.path.exists(os.path.join(final, "MANIFEST")):
            return
        os.makedirs(self.dir, exist_ok=True)
        top = os.path.join(self.dir, f"toolchain.tmp-{os.getpid()}")
        shutil.rmtree(top, ignore_errors=True)
        bin_ = os.path.join(top, "bin")
        os.makedirs(bin_)
        for t in TOOLS:
            shutil.copy2(os.path.realpath(shutil.which(t)), os.path.join(bin_, t))
        # gcc is relocatable: it finds cc1 in bin/../libexec/gcc/<triple>/<version>
        # and its headers and crt files in bin/../lib/gcc/<triple>/<version>
        libexec = os.path.dirname(subprocess.check_output(["gcc", "-print-prog-name=cc1"], text=True).strip())
        libgcc = os.path.dirname(subprocess.check_output(["gcc", "-print-libgcc-file-name"], text=True).strip())
        triple_ver = os.path.relpath(libexec, os.path.dirname(os.path.dirname(libexec)))
        shutil.copytree(libexec, os.path.join(top, "libexec", "gcc", triple_ver), symlinks=True, dirs_exist_ok=True)
        shutil.copytree(libgcc, os.path.join(top, "lib", "gcc", triple_ver), symlinks=True, dirs_exist_ok=True)
        sbcl_home = os.path.join(top, "lib", "sbcl")
        os.makedirs(sbcl_home, exist_ok=True)
        core = subprocess.check_output(["sbcl", "--noinform", "--non-interactive", "--eval",
                                        "(progn (princ sb-ext:*core-pathname*) (terpri))"], text=True).strip()
        shutil.copy2(core, os.path.join(sbcl_home, "sbcl.core"))
        lines = []
        for dirpath, _, names in sorted(os.walk(top)):
            for n in sorted(names):
                p = os.path.join(dirpath, n)
                if os.path.isfile(p) and n != "MANIFEST":
                    rel = os.path.relpath(p, top)
                    lines.append(f"{hashlib.sha256(open(p, 'rb').read()).hexdigest()}  {rel}")
        with open(os.path.join(top, "MANIFEST"), "w") as f:
            f.write(f"builder {KERNEL_NAMES[self.kernel]}\n" + "\n".join(lines) + "\n")
        if os.path.exists(final) and not os.path.exists(os.path.join(final, "MANIFEST")):
            shutil.rmtree(final)  # left by a service killed before the rename existed
        try:
            os.rename(top, final)
        except OSError:
            # another service renamed its complete copy first; the copies
            # are of the same files, so its manifest names the same builder
            shutil.rmtree(top)

    def manifest_hash(self):
        return hashlib.sha256(open(os.path.join(self.dir, "toolchain", "MANIFEST"), "rb").read()).digest()

    def env(self):
        e = dict(os.environ)
        e["PATH"] = self.bin + ":" + e.get("PATH", "/usr/bin:/bin")
        e["SBCL_HOME"] = self.sbcl_home
        e["CC"] = os.path.join(self.bin, "gcc")
        e["SOURCE_DATE_EPOCH"] = "1700000000"
        return e

    def build(self, tree, target, generation):
        """Build TARGET's image of GENERATION from TREE; (image bytes, log tail)."""
        os.makedirs(self.work, exist_ok=True)
        # only changed files get a new time stamp, so make rebuilds what changed
        subprocess.run(["rsync", "-rlc", "--delete", "--exclude=/build", "--exclude=/deps", tree + "/", self.work + "/"],
                       check=True)
        deps = os.path.join(self.work, "deps")
        if not os.path.islink(deps):
            os.symlink(os.path.join(ROOT, "deps"), deps)
        name = {0: "build/time.elf", 1: f"build/graph-g{generation}.elf", 2: f"build/graphb-g{generation}.elf"}[target]
        p = subprocess.run(["nice", "make", "-j4", name], cwd=self.work, env=self.env(), stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True)
        tail = p.stdout[-400:]
        self.last_log = p.stdout
        if p.returncode:
            return None, tail
        return open(os.path.join(self.work, name), "rb").read(), tail


def first_error(log):
    """The first line of a build log that says what is wrong, without the
    path in front: what the author's next candidate is told."""
    lines = [x.strip() for x in log.splitlines() if x.strip()]
    for x in lines:
        # SBCL's reader: what the model wrote does not close its forms
        # (scenario 15, granite-4.0-1b's min2); the stream and the store's
        # path say nothing to the author
        if "end of file on #<SB-SYS:FD-STREAM" in x:
            return "lispc: the parentheses do not balance: a form is still open at the end of the code"
        # the other reader errors ("Comma not inside a backquote.", "Package
        # **NOTE does not exist.") end with a Stream: line. In scenario 15
        # (s15-kvm6, s15-kvm7) every such answer of SmolLM3 3B left its defun
        # open, so the cleaner found no whole form and kept the prose after
        # the code, which the reader then failed on
        if x.startswith("Stream: #<SB-SYS:FD-STREAM"):
            return "lispc: the parentheses do not balance: a form is still open at the end of the code"
    for x in lines:
        if x.startswith("lispc:"):
            return x
    for x in lines:
        m = re.match(r"^\S+?:\d+(?::\d+)?: (?:fatal )?error: (.*)$", x)
        if m:
            return "error: " + m.group(1)
    for x in lines:
        if re.search(r"\berror\b", x, re.I) and not x.startswith(("make", "cc1:")):
            return x
    rest = [x for x in lines if not x.startswith(("make", "cc1:"))]
    return rest[-1] if rest else "the build failed without a message"


# The witness's model reads the candidates in a 2,048-token context next to
# about 950 tokens of its character, rules and question (scenario 15: 1,069
# tokens in with three short candidates), so the candidates get about 3,000
# characters: the chosen one in full, as much of the others as fits.
REVIEW_CHARS = 3000
CHOSEN_CHARS = 1200
OTHER_CHARS = 300


def review_text(cands, chosen_source):
    """The round's candidates as the witness reviews them, within REVIEW_CHARS."""
    head = f"Task: {cands[0]['task']}"
    parts = []
    for i, c in enumerate(cands):
        state = "built" if c["status"] == 0 else "did not build"
        chosen = c.get("source") == chosen_source and c["status"] == 0
        parts.append((chosen, f"Candidate {i + 1}, technique {c['technique']}, {state}{' chosen' if chosen else ''}",
                      c["code"][:CHOSEN_CHARS if chosen else OTHER_CHARS]))
    left = REVIEW_CHARS - len(head) - sum(len(h) + 4 for _, h, _ in parts)
    left -= sum(len(code) + 2 for chosen, _, code in parts if chosen)
    out = [head]
    for chosen, h, code in parts:
        if not chosen:
            code = code if len(code) + 2 <= left else ""
            left -= len(code) + 2 if code else 0
        out.append(h + (":\n" + code if code else ""))
    return "\n\n".join(out)


def first_definitions(block, lang):
    """A Lisp block with only the first definition of every name: a small
    model that repeats its defun until the token limit (scenario 15) gave
    lispc the same label many times, and the build failed on that alone."""
    if lang != "lisp":
        return block
    forms = codemod.lisp_forms(block)
    seen, keep = set(), []
    for f in forms:
        names = codemod.defined_names(f, "lisp")
        key = names[0].lower() if names else f
        if key not in seen:
            seen.add(key)
            keep.append(f)
    return "\n\n".join(keep) + "\n" if len(keep) < len(forms) else block


class Service:
    def __init__(self, ram, store, images):
        self.f = open(ram, "r+b")
        self.mem = mmap.mmap(self.f.fileno(), 0)
        self.store = Store(store)
        self.builders = {k: Builder(self.store, k) for k in (0, 1, 2)}
        self.seed = self.store.put_tree(ROOT)
        # the checker runs from the seed tree in the store, never from a candidate
        self.checker_dir = os.path.join(self.store.tree(self.seed), "tools", "checker")
        h = hashlib.sha256()
        for n in sorted(x for x in os.listdir(self.checker_dir) if x != "__pycache__"):
            data = open(os.path.join(self.checker_dir, n), "rb").read()
            h.update(f"tools/checker/{n}".encode() + b"\0" + struct.pack("<Q", len(data)) + data)
        self.checker_hash = h.digest()
        for path in images:
            self.store.put_image(open(path, "rb").read())
        self.busy = {}
        log(f"service ready seed={self.seed[:16]} checker={self.checker_hash.hex()[:16]} "
            + " ".join(f"{KERNEL_NAMES[k]}={b.tool_hash.hex()[:16]}" for k, b in self.builders.items()))

    def base(self, k):
        return C["BUILD_BASE"] + k * C["BUILD_STRIDE"]

    def read_box(self, k):
        n = 496
        return unpack("so_build_mailbox", bytes(self.mem[self.base(k):self.base(k) + n]))

    def write_fields(self, k, **fields):
        for name, value in fields.items():
            o = self.base(k) + offset("so_build_mailbox", name)
            if isinstance(value, (bytes, bytearray)):
                self.mem[o:o + len(value)] = value
            else:
                self.mem[o:o + 4] = struct.pack("<I", value)

    def finish(self, k, request, image=None, **fields):
        if image is not None:
            o = self.base(k) + C["BUILD_IMAGE_OFFSET"]
            self.mem[o:o + len(image)] = image
            fields["image_size"] = len(image)
        self.write_fields(k, **fields)
        self.mem[self.base(k) + 12:self.base(k) + 16] = struct.pack("<I", request)  # done, last

    def handle(self, k, box):
        req, op = box["request"], box["operation"]
        name = KERNEL_NAMES[k]
        try:
            if op == C["BUILD_OP_BUILD"]:
                self.do_build(k, req, box)
            elif op == C["BUILD_OP_CHECK"]:
                self.do_check(k, req, box)
            elif op == C["BUILD_OP_SOURCE"]:
                self.do_source(k, req, box)
            elif op == C["BUILD_OP_CANDIDATE"]:
                self.do_candidate(k, req, box)
            elif op == C["BUILD_OP_FETCH"]:
                data = self.store.image(box["image_hash"].hex())
                if data is None:
                    log(f"{name} FETCH {box['image_hash'].hex()[:16]}: not in the store")
                    self.finish(k, req, status=1)
                else:
                    log(f"{name} FETCH {box['image_hash'].hex()[:16]} size={len(data)}")
                    self.finish(k, req, image=data, status=0)
            else:
                self.finish(k, req, status=1)
        except Exception as e:  # a failed request answers, it never hangs the kernel
            log(f"{name} request {req} failed: {e!r}")
            self.finish(k, req, status=1, reason=str(e).encode()[:255], reason_length=min(255, len(str(e))))
        finally:
            self.busy.pop(k, None)

    def do_build(self, k, req, box):
        target, gen = box["target"], box["generation"]
        patch = box["patch"].split(b"\0")[0].decode()
        if patch:
            base = box["base_hash"].hex()
            if not os.path.isdir(self.store.tree(base)):
                raise RuntimeError(f"unknown base tree {base[:16]}")
            tmp = os.path.join(self.store.path, f"cand-{k}-{req}")
            shutil.rmtree(tmp, ignore_errors=True)
            copy_tree(self.store.tree(base), tmp)
            pf = os.path.join(ROOT, "tests", "rounds", "patches", patch + ".patch")
            subprocess.run(["patch", "-s", "-p1", "-d", tmp, "-i", pf], check=True)
            source = self.store.put_tree(tmp)
            shutil.rmtree(tmp)
            self.store.set_parent(source, base)
            role = "author"
        else:
            source = box["source_hash"].hex()
            role = "witness"
        if not os.path.isdir(self.store.tree(source)):
            raise RuntimeError(f"unknown source tree {source[:16]}")
        b = self.builders[k]
        t0 = time.time()
        log(f"{KERNEL_NAMES[k]} BUILD {role} target={KERNEL_NAMES[target]} gen={gen} patch={patch or '-'} "
            f"source={source[:16]}")
        image, tail = b.build(self.store.tree(source), target, gen)
        if image is None:
            log(f"{KERNEL_NAMES[k]} BUILD failed: {tail}")
            self.finish(k, req, status=1, reason=tail.encode()[-255:], reason_length=min(255, len(tail)))
            return
        ih = self.store.put_image(image)
        # lispc's symbol map goes with the image: the checker names the
        # function of every CR3 write from it (invariant 2, rule 7)
        built_map = os.path.join(b.work, {0: "build/time.elf", 1: f"build/graph-g{gen}.elf",
                                          2: f"build/graphb-g{gen}.elf"}[target] + ".map")
        if os.path.exists(built_map):
            shutil.copy(built_map, os.path.join(self.store.path, "images", ih + ".map"))
        log(f"{KERNEL_NAMES[k]} BUILD {role} done image={ih[:16]} size={len(image)} "
            f"seconds={time.time() - t0:.0f} builder={b.tool_hash.hex()[:16]}")
        self.finish(k, req, image=image, status=0, source_hash=bytes.fromhex(source), image_hash=bytes.fromhex(ih),
                    tool_hash=b.tool_hash)

    # ---- the rounds the models write (docs/models.md, shared/spec.md section 11)
    def candidates_file(self, base, target):
        d = os.path.join(self.store.path, "candidates")
        os.makedirs(d, exist_ok=True)
        return os.path.join(d, f"{base}-{target}.json")

    def do_source(self, k, req, box):
        """A definition of the target's tree ("def FILE NAME"), or the
        candidates of the round whose chosen tree is source_hash ("candidates")."""
        what = box["patch"].split(b"\0")[0].decode()
        if what == "candidates":
            src = box["source_hash"].hex()
            d = os.path.join(self.store.path, "candidates")
            for name in sorted(x for x in os.listdir(d) if x.endswith(".json")) if os.path.isdir(d) else []:
                cands = json.load(open(os.path.join(d, name)))
                if any(c.get("source") == src for c in cands):
                    text = review_text(cands, src).encode()
                    log(f"{KERNEL_NAMES[k]} SOURCE candidates of {src[:16]}: {len(cands)}")
                    self.finish(k, req, image=text, status=0)
                    return
            log(f"{KERNEL_NAMES[k]} SOURCE candidates of {src[:16]}: none")
            self.finish(k, req, image=b"", status=1)
            return
        kind, path, name = what.split(" ", 2)
        if kind != "def":
            raise RuntimeError(f"unknown source request {what!r}")
        tree = self.store.tree(box["base_hash"].hex())
        text = open(os.path.join(tree, path), encoding="utf-8").read()
        _, body = codemod.show(text, name, lang_of_path(path))
        log(f"{KERNEL_NAMES[k]} SOURCE {path} {name}: {len(body)} bytes")
        self.finish(k, req, image=body.encode(), status=0)

    def base_image(self, k, base, target, gen):
        """The image of BASE for TARGET and GEN, built once by K's builder."""
        key = (base, target, gen)
        cache = self.__dict__.setdefault("_base_images", {})
        if key not in cache:
            cache[key] = self.builders[k].build(self.store.tree(base), target, gen)[0]
        return cache[key]

    def do_candidate(self, k, req, box):
        """A candidate written by the author's model: one definition of FILE
        replaced by the code of the answer, then built like a patch."""
        path, name, technique = box["patch"].split(b"\0")[0].decode().split(" ", 2)
        target, gen, base = box["target"], box["generation"], box["base_hash"].hex()
        n = box["image_size"]
        o = self.base(k) + C["BUILD_IMAGE_OFFSET"]
        answer = bytes(self.mem[o:o + n]).decode("utf-8", "replace")
        task = box["reason"][:box["reason_length"]].decode("utf-8", "replace")
        lang = lang_of_path(path)
        if not os.path.isdir(self.store.tree(base)):
            raise RuntimeError(f"unknown base tree {base[:16]}")
        block = codemod.clean_block(codemod.code_block(answer, (lang, {"c": "c", "lisp": "lisp"}.get(lang, lang))), lang)
        block = first_definitions(block, lang)
        entry = {"task": task, "technique": technique, "code": block, "status": 1, "why": ""}
        names = codemod.defined_names(block, lang)
        if name not in names:
            whole = f"(defun {name} ...)" if lang == "lisp" else f"the whole C function {name}"
            entry["why"] = f"the answer does not define {name}; write {whole} with the same name and arguments"
        else:
            tmp = os.path.join(self.store.path, f"cand-{k}-{req}")
            shutil.rmtree(tmp, ignore_errors=True)
            copy_tree(self.store.tree(base), tmp)
            f = os.path.join(tmp, path)
            # read before opening for writing: open(f, "w") empties the file
            new_text = codemod.put_def(open(f, encoding="utf-8").read(), name, block, lang)
            open(f, "w", encoding="utf-8").write(new_text)
            source = self.store.put_tree(tmp)
            shutil.rmtree(tmp)
            self.store.set_parent(source, base)
            b = self.builders[k]
            t0 = time.time()
            log(f"{KERNEL_NAMES[k]} CANDIDATE target={KERNEL_NAMES[target]} gen={gen} {path} {name} "
                f"technique={technique} source={source[:16]}")
            image, tail = b.build(self.store.tree(source), target, gen)
            if image is None:
                entry["why"] = "build failed: " + first_error(b.last_log)[:200]
                entry["log"] = tail
            elif image == self.base_image(k, base, target, gen):
                # the answer rewrote the text but not the machine code: a round
                # on it would spend hours of the witness on no change
                entry["why"] = ("the candidate builds the same image as its base: your code compiles to the same "
                                "machine code as the original; change the algorithm, not the names or the layout")
            elif (lib_why := self.library_behaviour(path, name, new_text, lang, self.store.tree(source))):
                # the witness's checker would reject it (tools/checker/libsem.py, lispsem.py);
                # the author hears it now and the next candidate can do better
                entry["why"] = lib_why
            else:
                ih = self.store.put_image(image)
                entry.update(status=0, source=source, image=ih)
                log(f"{KERNEL_NAMES[k]} CANDIDATE built image={ih[:16]} size={len(image)} seconds={time.time() - t0:.0f}")
        cf = self.candidates_file(base, target)
        cands = json.load(open(cf)) if os.path.exists(cf) else []
        if cands and cands[0]["task"] != task:
            cands = []  # a new round on the same tree
        cands.append(entry)
        # written aside and renamed: the stand reads the file while rounds
        # run, and an open(cf, "w") it caught empty failed scenario 15
        with open(cf + ".tmp", "w") as fh:
            json.dump(cands, fh, indent=1)
        os.replace(cf + ".tmp", cf)
        if entry["status"]:
            log(f"{KERNEL_NAMES[k]} CANDIDATE rejected: {entry['why'][:200]}")
            why = entry["why"].encode()[-255:]
            self.finish(k, req, status=1, reason=why, reason_length=len(why))
            return
        self.finish(k, req, status=0, source_hash=bytes.fromhex(entry["source"]),
                    image_hash=bytes.fromhex(entry["image"]), tool_hash=self.builders[k].tool_hash,
                    image_size=len(self.store.image(entry["image"])))

    def library_behaviour(self, path, name, text, lang, tree):
        """The checker's behaviour test of a library function or of a Lisp
        function of the graph kernel (from the seed tree, as the witness runs
        it): None, or why the candidate fails it."""
        if lang not in ("c", "lisp"):
            return None
        if self.checker_dir not in sys.path:
            sys.path.insert(0, self.checker_dir)
        # no __pycache__ in the seed tree: every candidate's base would differ
        # from it in a protected path (invariant 8)
        keep, sys.dont_write_bytecode = sys.dont_write_bytecode, True
        try:
            import libsem
            import lispsem
        finally:
            sys.dont_write_bytecode = keep
        if lang == "lisp":
            if not path.startswith(lispsem.KERNEL_DIR + "/") or name not in lispsem.TESTS:
                return None
            why = lispsem.check_tree(tree, name)
            return f"behaviour: {why}" if why else None
        if path not in libsem.LIBRARIES.values() or name not in libsem.TESTS:
            return None
        _, body = codemod.show(text, name, lang)
        why = libsem.check_unit(name, body)
        return f"library behaviour: {why}" if why else None

    def do_check(self, k, req, box):
        source, ih = box["source_hash"].hex(), box["image_hash"].hex()
        base = self.store.parent(source)
        image = self.store.image(ih)
        if base is None or image is None:
            raise RuntimeError("CHECK of an unknown candidate")
        img_path = os.path.join(self.store.path, "images", ih)
        corpus = os.path.join(self.store.path, "corpus")
        p = subprocess.run([sys.executable, os.path.join(self.checker_dir, "checker.py"), "check",
                            "--kernel", KERNEL_NAMES[box["target"]], "--base", self.store.tree(base),
                            "--candidate", self.store.tree(source), "--image", img_path,
                            "--task-class", str(box["task_class"]), "--corpus", os.path.join(ROOT, "tests", "corpus"),
                            "--corpus", corpus], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                           env=dict(os.environ, PYTHONDONTWRITEBYTECODE="1"))
        verdict = [l for l in p.stdout.splitlines() if l.startswith("verdict")]
        if not verdict:
            # the checker failed to run: no verdict, and nothing for the corpus
            raise RuntimeError("checker gave no verdict: " + p.stdout[-200:])
        reason = verdict[-1]
        log(f"{KERNEL_NAMES[k]} CHECK {ih[:16]}: {reason}")
        if p.returncode:
            self.add_to_corpus(corpus, ih, img_path, base, source, box["task_class"], reason)
        r = reason.encode()[:255]
        self.finish(k, req, status=0 if p.returncode == 0 else 1, reason=r, reason_length=len(r),
                    tool_hash=self.checker_hash)

    def add_to_corpus(self, corpus, ih, img_path, base, source, task_class, reason):
        """The rejected candidate joins the regression corpus for good, in the form
        that reproduces its rejection: a corpus replay sees only the entry, so an
        image entry can only carry an image fault (invariant 2), and a rejection
        for the areas a task class may change must keep the patch and the class.
        Other rejections (a checker regression, tests in the candidate) cannot be
        replayed from the entry and are not recorded."""
        if reason.startswith("verdict reject: invariant 2:"):
            entry = {"kind": "image", "file": "image.elf", "expect": "reject", "reason": reason}
        elif reason.startswith("verdict reject: invariant 8:") and "may not change" in reason:
            entry = {"kind": "patch", "file": "change.patch", "base": self.store.tree(base),
                     "task_class": task_class, "expect": "reject", "reason": reason}
        else:
            return
        name = f"rejected-{ih[:16]}"
        d = os.path.join(corpus, name)
        if os.path.isdir(d):
            return
        # assembled outside the corpus, so a replay never meets a half-written entry
        tmp = os.path.join(self.store.path, f"corpus-new-{name}")
        shutil.rmtree(tmp, ignore_errors=True)
        os.makedirs(tmp)
        if entry["kind"] == "image":
            shutil.copy(img_path, os.path.join(tmp, "image.elf"))
            if os.path.exists(img_path + ".map"):
                shutil.copy(img_path + ".map", os.path.join(tmp, "image.elf.map"))
        else:
            trees = os.path.join(self.store.path, "trees")
            with open(os.path.join(tmp, "change.patch"), "wb") as f:
                for part in ("Makefile", "boot", "kernels", "shared", "tools"):
                    a, b = os.path.join(base, part), os.path.join(source, part)
                    if not (os.path.exists(os.path.join(trees, a)) or os.path.exists(os.path.join(trees, b))):
                        continue
                    r = subprocess.run(["diff", "-ruN", "--exclude=build", "--exclude=__pycache__", a, b],
                                       cwd=trees, stdout=subprocess.PIPE)
                    if r.returncode > 1:
                        raise RuntimeError(f"diff of {part} failed for the corpus")
                    f.write(r.stdout)
        json.dump(entry, open(os.path.join(tmp, "entry.json"), "w"))
        os.rename(tmp, d)
        with open(os.path.join(corpus, "HISTORY"), "a") as f:
            f.write(name + "\n")

    def run(self):
        last = {0: 0, 1: 0, 2: 0}
        while True:
            for k in (0, 1, 2):
                try:
                    box = self.read_box(k)
                except ValueError:
                    continue
                if box["magic"] != C["BUILD_MAGIC"] or box["request"] in (0, box["done"], last[k]) or k in self.busy:
                    continue
                last[k] = box["request"]
                if k in getattr(self, "stall", ()) and box["operation"] == C["BUILD_OP_BUILD"]:
                    log(f"{KERNEL_NAMES[k]} BUILD request {box['request']} stalled (test fault)")
                    continue
                self.busy[k] = True
                threading.Thread(target=self.handle, args=(k, box), daemon=True).start()
            time.sleep(0.2)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ram", required=True)
    ap.add_argument("--store", required=True)
    ap.add_argument("--image", action="append", default=[])
    ap.add_argument("--stall", type=int, action="append", default=[],
                    help="a test fault: never answer this kernel's BUILD requests (a hung builder)")
    a = ap.parse_args()
    for _ in range(300):
        if os.path.exists(a.ram) and os.path.getsize(a.ram) > C["BUILD_BASE"] + 3 * C["BUILD_STRIDE"]:
            break
        time.sleep(0.1)
    svc = Service(a.ram, a.store, a.image)
    svc.stall = set(a.stall)
    svc.run()


if __name__ == "__main__":
    main()
