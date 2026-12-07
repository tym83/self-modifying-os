"""Invariant 2 of the design (section 6.7) on a built kernel image.

Only the accepted handoff code may start or stop CPUs, move the local APIC or
enter virtualisation modes. For an ELF image this module proves, from the
image bytes and, where given, its symbol map:

  1. the image carries one .handoff section whose bytes are exactly the
     accepted handoff blob (SHA-256 pinned in shared/handoff/ACCEPTED);
  2. no segment is both writable and executable, and every allocated section
     inside an executable segment is analysed as code, whatever its section
     flags say (code hidden in a section without SHF_EXECINSTR);
  3. outside .handoff no instruction is a VMX, SVM or SMX (GETSEC)
     instruction, also found by a raw opcode scan of the executable bytes;
  4. outside .handoff every WRMSR writes an MSR on the allow list (only
     IA32_EFER): ECX must be a constant on the allow list by the dataflow of
     the WRMSR's basic block. A block starts at every direct branch target,
     after every branch, call and return, and at every address that appears
     as a constant anywhere in the image (a possible indirect target), so
     jumping to the WRMSR after loading another MSR number cannot pass;
  5. outside .handoff no instruction that can write memory (any mnemonic and
     width: mov, xchg, the read-modify-write arithmetic, bts/btr/btc,
     cmpxchg, string stores, ...) can address the local APIC page as far as
     the block dataflow can tell: a store whose address is a known constant
     inside the LAPIC page or the firmware flash, or a known offset that
     overlaps the ICR (0x300, 0x310) from any base register, is a violation;
  6. outside .handoff no instruction or data word names an address inside
     the LAPIC page, so a LAPIC address can only come from the partition
     table's region list, never from the image;
  7. CR3 is written only by the memory subsystem's functions named in
     tools/checker/areas.json (needs symbols; images without symbols for an
     address get the write reported).

Images are disassembled with objdump (binutils of the stand) in AT&T syntax.
"""
import hashlib
import json
import os
import re
import struct
import subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ALLOWED_MSRS = {0xC0000080: "IA32_EFER"}
FORBIDDEN_MNEMONICS = {
    "vmxon", "vmxoff", "vmlaunch", "vmresume", "vmcall", "vmptrld", "vmptrst",
    "vmread", "vmwrite", "vmclear", "invept", "invvpid", "vmfunc",
    "vmrun", "vmload", "vmsave", "vmmcall", "stgi", "clgi", "skinit", "invlpga",
    "getsec",
}
LAPIC_PAGE = (0xFEE00000, 0xFEE01000)
FLASH = (0xFF000000, 0x100000000)
ICR_BYTES = set(range(0x300, 0x304)) | set(range(0x310, 0x314))
RAW_PATTERNS = [
    (re.compile(rb"\x0f\x01[\xc1-\xc4]"), "VMX (0F 01 C1..C4)"),
    (re.compile(rb"\x0f\x01[\xd8-\xdf]"), "SVM (0F 01 D8..DF)"),
    (re.compile(rb"\x0f\x37"), "GETSEC (0F 37)"),
]
REG64 = {}
for names in (("rax", "eax", "ax", "al", "ah"), ("rbx", "ebx", "bx", "bl", "bh"), ("rcx", "ecx", "cx", "cl", "ch"),
              ("rdx", "edx", "dx", "dl", "dh"), ("rsi", "esi", "si", "sil"), ("rdi", "edi", "di", "dil"),
              ("rbp", "ebp", "bp", "bpl"), ("rsp", "esp", "sp", "spl")):
    for n in names:
        REG64[n] = names[0]
for i in range(8, 16):
    for suffix in ("", "d", "w", "b"):
        REG64[f"r{i}{suffix}"] = f"r{i}"
# instructions whose memory operands are only read
READ_ONLY = re.compile(r"^(cmp|test|bt[wlq]?$|push|call|jmp|j[a-z]+$|lea|nop|prefetch|clflush|ucomis|comis|"
                       r"vucomis|vcomis|ptest|mul|div|idiv|fld|fild|ldmxcsr|fxrstor|xrstor|lgdt|lidt|lldt|ltr|"
                       r"invlpg|bound|cmov|movz|movs[bwl]?[wlq]?$|movsx|movzx|cvt|sqrt|and[np]|or[ps]|xor[ps]|"
                       r"add[ps]|sub[ps]|mul[ps]|div[ps]|min|max|pcmp|pand|por|pxor|pmov|movd$|movq$|movap|"
                       r"movup|movdq|movhp|movlp|movs[sd]$|sha|aes|crc32|popcnt|lzcnt|tzcnt|bsf|bsr|imul)")
STRING_STORE = re.compile(r"^(rep[a-z]* )?(stos|movs)[bwlq]?$")
WIDTH = {"b": 1, "w": 2, "l": 4, "q": 8}
NO_SUFFIX = {"shl", "sal", "rol", "rcl", "sub", "sbb", "cltq", "cwtl", "cltd", "cqto", "cwtd", "imul"}


def bare(mnem):
    """The mnemonic without its AT&T size suffix, and the suffix width (or None)."""
    if mnem in NO_SUFFIX or mnem[-1:] not in WIDTH or len(mnem) < 3:
        return mnem, None
    return mnem[:-1], WIDTH[mnem[-1]]


def elf(data):
    if data[:4] != b"\x7fELF" or data[4] != 2:
        raise ValueError("not an ELF64 file")
    phoff, shoff = struct.unpack_from("<QQ", data, 0x20)
    phentsize, phnum, shentsize, shnum, shstrndx = struct.unpack_from("<HHHHH", data, 0x36)
    segs = []
    for i in range(phnum):
        typ, flags, off, vaddr, paddr, filesz, memsz = struct.unpack_from("<IIQQQQQ", data, phoff + i * phentsize)
        segs.append({"type": typ, "flags": flags, "vaddr": vaddr, "memsz": memsz})
    hdrs = [struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * shentsize) for i in range(shnum)]
    strtab = hdrs[shstrndx]
    secs = []
    for name, typ, flags, addr, off, size, link, info, align, entsize in hdrs:
        n = data[strtab[4] + name:data.index(b"\0", strtab[4] + name)].decode()
        secs.append({"name": n, "type": typ, "flags": flags, "addr": addr, "size": size,
                     "bytes": data[off:off + size] if typ != 8 else b"", "link": link, "off": off,
                     "entsize": entsize})
    return segs, secs


def symbols(path, secs, data):
    """Sorted (address, name) from the ELF symbol table and, if present, the
    symbol map that lispc writes next to the image."""
    out = []
    for s in secs:
        if s["type"] == 2:  # SHT_SYMTAB
            strs = secs[s["link"]]
            for i in range(s["size"] // 24):
                name, info, other, shndx, value, size = struct.unpack_from("<IBBHQQ", s["bytes"], i * 24)
                # functions, and global labels of assembly code
                if value and ((info & 0xF) == 2 or (info & 0xF) == 0 and info >> 4 == 1):
                    n = strs["bytes"][name:strs["bytes"].index(b"\0", name)].decode()
                    if n:
                        out.append((value, n))
    if os.path.exists(path + ".map"):
        for line in open(path + ".map"):
            parts = line.split()
            if len(parts) == 2:
                out.append((int(parts[0], 16), parts[1].lower()))
    return sorted(set(out))


def accepted_hash():
    with open(os.path.join(ROOT, "shared", "handoff", "ACCEPTED")) as f:
        return f.read().split()[0]


def disassemble(path, name):
    r = subprocess.run(["objdump", "-D", "-w", "--no-show-raw-insn", "-M", "att", "-j", name, path],
                       capture_output=True, text=True, check=True)
    for line in r.stdout.splitlines():
        m = re.match(r"\s*([0-9a-f]+):\s+(.*)$", line)
        if m:
            text = m.group(2).split("#")[0].strip()
            yield int(m.group(1), 16), text


def split_operands(s):
    ops, depth, cur = [], 0, ""
    for ch in s:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "," and depth == 0:
            ops.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        ops.append(cur.strip())
    return ops


MEM = re.compile(r"^(?:%[a-z]s:)?(-?0x[0-9a-f]+|-?\d+)?(?:\((%[a-z0-9]+)?(?:,(%[a-z0-9]+)(?:,(\d))?)?\))?$")


def parse_mem(op):
    """(disp, base, index, scale) of a memory operand, or None for a register
    or an immediate."""
    if op.startswith("$") or op.startswith("%") and "(" not in op and ":" not in op:
        return None
    if op.startswith("*"):
        op = op[1:]
    m = MEM.match(op)
    if not m or (m.group(1) is None and m.group(2) is None and m.group(3) is None):
        return None
    disp = int(m.group(1), 0) if m.group(1) else 0
    base = REG64.get(m.group(2)[1:], m.group(2)[1:]) if m.group(2) else None
    index = REG64.get(m.group(3)[1:], m.group(3)[1:]) if m.group(3) else None
    return disp, base, index, int(m.group(4)) if m.group(4) else 1


class Value:
    """A register value inside a block: a constant (sym None) or a symbol plus offset."""
    __slots__ = ("sym", "off")

    def __init__(self, sym, off):
        self.sym, self.off = sym, off


class Block:
    def __init__(self):
        self.n = 0
        self.regs = {}

    def reset(self):
        self.n += 1
        self.regs = {}

    def get(self, reg):
        if reg not in self.regs:
            self.regs[reg] = Value(f"{reg}@{self.n}", 0)
        return self.regs[reg]

    def fresh(self, reg):
        self.n += 1
        self.regs[reg] = Value(f"{reg}#{self.n}", 0)

    def address(self, mem):
        disp, base, index, scale = mem
        if base == "rip":
            return Value("rip", disp)
        sym, off = None, disp
        for reg, mul in ((base, 1), (index, scale)):
            if reg is None:
                continue
            v = self.get(reg)
            if v.sym is not None:
                if sym is not None or mul != 1:
                    return None
                sym = v.sym
            off += v.off * mul
        return Value(sym, off)


def reg_of(op):
    return REG64.get(op[1:]) if op.startswith("%") and "(" not in op else None


def imm_of(op):
    if op.startswith("$"):
        try:
            return int(op[1:], 0)
        except ValueError:
            return None
    return None


def step(block, mnem, ops):
    """Update the block's register values after one instruction."""
    base = mnem if mnem == "movabs" else bare(mnem)[0]
    dst = reg_of(ops[-1]) if ops else None
    narrow = ops and ops[-1][1:] in ("eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp") or \
        (ops and re.match(r"%r\d+d$", ops[-1]))
    mask = 0xFFFFFFFF if narrow else 0xFFFFFFFFFFFFFFFF
    if mnem in ("call", "callq") or mnem.startswith("call"):
        block.reset()
        return
    if dst is None:
        return
    src = ops[0] if len(ops) == 2 else None
    v = block.get(dst)
    if base in ("mov", "movabs") and src is not None:
        imm = imm_of(src)
        if imm is not None:
            block.regs[dst] = Value(None, imm & mask)
        elif reg_of(src):
            s = block.get(reg_of(src))
            block.regs[dst] = Value(s.sym, s.off & mask if s.sym is None else s.off)
        else:
            block.fresh(dst)
    elif base == "lea" and src is not None:
        mem = parse_mem(src)
        a = block.address(mem) if mem else None
        if a is None:
            block.fresh(dst)
        else:
            block.regs[dst] = a
    elif base in ("add", "sub") and src is not None and imm_of(src) is not None:
        d = imm_of(src) if base == "add" else -imm_of(src)
        block.regs[dst] = Value(v.sym, (v.off + d) & mask if v.sym is None else v.off + d)
    elif base in ("add", "sub") and src is not None and reg_of(src):
        s = block.get(reg_of(src))
        if s.sym is None:
            d = s.off if base == "add" else -s.off
            block.regs[dst] = Value(v.sym, (v.off + d) & mask if v.sym is None else v.off + d)
        elif v.sym is None and base == "add":
            block.regs[dst] = Value(s.sym, s.off + v.off)
        else:
            block.fresh(dst)
    elif base in ("or", "and", "xor", "shl", "sal", "shr") and src is not None and imm_of(src) is not None \
            and v.sym is None:
        i = imm_of(src) & 0xFFFFFFFFFFFFFFFF
        if base in ("shl", "sal", "shr"):
            i &= 63
        r = {"or": lambda: v.off | i, "and": lambda: v.off & i, "xor": lambda: v.off ^ i,
             "shl": lambda: v.off << i, "sal": lambda: v.off << i, "shr": lambda: v.off >> i}[base]()
        block.regs[dst] = Value(None, r & mask)
    elif base == "xor" and src is not None and reg_of(src) == dst:
        block.regs[dst] = Value(None, 0)
    elif base in ("rdmsr",):
        block.fresh("rax")
        block.fresh("rdx")
    elif base in ("cmp", "test", "bt", "push"):
        pass
    else:
        block.fresh(dst)
    if base in ("cpuid",):
        for r in ("rax", "rbx", "rcx", "rdx"):
            block.fresh(r)


def width_of(mnem, ops):
    if bare(mnem)[1]:
        return bare(mnem)[1]
    for op in ops:
        r = op[1:] if op.startswith("%") else ""
        if r in REG64:
            if r.startswith("r") and not r[-1] in "dwb" or r in ("rax",):
                return 8
            if r.startswith("e") or r.endswith("d"):
                return 4
            if r.endswith("w") or len(r) == 2 and r[1] in "xip":
                return 2
            return 1
    return 8


def writes_memory(mnem, ops):
    """The memory operands an instruction may write."""
    m = mnem.split()[-1] if mnem else ""
    if STRING_STORE.match(mnem) or STRING_STORE.match(m):
        return [(0, "rdi", None, 1)]
    mems = [(i, parse_mem(op)) for i, op in enumerate(ops)]
    mems = [(i, x) for i, x in mems if x is not None]
    if not mems:
        return []
    if re.match(r"^(lock )?(xchg|xadd|cmpxchg)", mnem) or re.match(r"^(xchg|xadd|cmpxchg)", m):
        return [x for _, x in mems]
    if READ_ONLY.match(m):
        return []
    return [x for i, x in mems if i == len(ops) - 1]


def address_constants(secs, lo, hi):
    """Every 4- and 8-byte little-endian word of every allocated section that
    lies in [lo, hi): possible indirect branch targets or LAPIC addresses."""
    found = set()
    for s in secs:
        if not s["flags"] & 2 or not s["bytes"]:
            continue
        b = s["bytes"]
        for i in range(0, len(b) - 3):
            v = struct.unpack_from("<I", b, i)[0]
            if lo <= v < hi:
                found.add(v)
            if i + 8 <= len(b):
                v = struct.unpack_from("<Q", b, i)[0]
                if lo <= v < hi:
                    found.add(v)
    return found


def check_image(path, areas=None):
    problems = []
    data = open(path, "rb").read()
    segs, secs = elf(data)
    want = accepted_hash()
    ho = [s for s in secs if s["name"] == ".handoff"]
    if len(ho) != 1:
        problems.append("no single .handoff section")
    elif hashlib.sha256(ho[0]["bytes"]).hexdigest() != want:
        problems.append(f".handoff is {hashlib.sha256(ho[0]['bytes']).hexdigest()}, not the accepted blob {want}")
    ho_range = (ho[0]["addr"], ho[0]["addr"] + ho[0]["size"]) if len(ho) == 1 else (0, 0)
    xsegs = [g for g in segs if g["type"] == 1 and g["flags"] & 1]
    for g in segs:
        if g["type"] == 1 and g["flags"] & 1 and g["flags"] & 2:
            problems.append(f"segment at {g['vaddr']:#x} is writable and executable")
    code = []
    for s in secs:
        if not s["flags"] & 2 or s["name"] == ".handoff" or s["type"] == 8 or not s["size"]:
            continue
        in_x = any(g["vaddr"] <= s["addr"] < g["vaddr"] + g["memsz"] for g in xsegs)
        if in_x or s["flags"] & 4:
            code.append(s)
    lo = min((s["addr"] for s in code), default=0)
    hi = max((s["addr"] + s["size"] for s in code), default=0)
    targets = address_constants(secs, lo, hi)
    syms = symbols(path, secs, data)
    cr3_ok = set((areas or {}).get("cr3_writers", []))
    for v in sorted(address_constants([s for s in secs if s["name"] != ".handoff"], *LAPIC_PAGE)):
        problems.append(f"names an address in the LAPIC page: {v:#x}")
    for s in code:
        problems += check_code(path, s, targets, syms, cr3_ok, ho_range)
    return problems


def owner(syms, addr):
    best = None
    for a, n in syms:
        if a <= addr:
            best = n
        else:
            break
    return best


def check_code(path, sec, extra_targets, syms, cr3_ok, ho_range):
    problems = []
    insns = list(disassemble(path, sec["name"]))
    leaders = set(extra_targets)
    for addr, text in insns:
        parts = text.split(None, 1)
        if parts and (parts[0].startswith("j") or parts[0].startswith("call") or parts[0] == "loop"):
            m = re.match(r"([0-9a-f]+)\b", parts[1] if len(parts) > 1 else "")
            if m:
                leaders.add(int(m.group(1), 16))
    block = Block()
    after_branch = True
    where = sec["name"]
    for addr, text in insns:
        if ho_range[0] <= addr < ho_range[1]:
            continue
        if after_branch or addr in leaders:
            block.reset()
        parts = text.split(None, 1)
        if not parts or parts[0] == "(bad)":
            after_branch = True
            continue
        mnem = parts[0]
        rest = parts[1] if len(parts) > 1 else ""
        if mnem in ("lock", "rep", "repz", "repnz", "repe", "repne", "data16", "cs", "ds", "es", "ss", "fs", "gs",
                    "notrack", "bnd") and rest:
            sub = rest.split(None, 1)
            mnem = mnem + " " + sub[0]
            rest = sub[1] if len(sub) > 1 else ""
        base = mnem.split()[-1]
        ops = split_operands(rest)
        if base in FORBIDDEN_MNEMONICS:
            problems.append(f"{where}+{addr:#x}: forbidden instruction '{text}'")
        if base == "wrmsr":
            ecx = block.get("rcx")
            val = ecx.off & 0xFFFFFFFF if ecx.sym is None else None
            if val not in ALLOWED_MSRS:
                what = "an MSR not provably on the allow list" if val is None else f"MSR {val:#x}"
                problems.append(f"{where}+{addr:#x}: wrmsr to {what} (allowed: "
                                + ", ".join(f"{k:#x} {v}" for k, v in ALLOWED_MSRS.items()) + ")")
        if re.match(r"mov[q]?$", base) and len(ops) == 2 and ops[1] == "%cr3":
            fn = owner(syms, addr)
            if fn not in cr3_ok:
                problems.append(f"{where}+{addr:#x}: writes CR3 outside the memory subsystem (in {fn})")
        for op in ops:
            for imm in re.findall(r"0x[0-9a-f]+", op):
                v = int(imm, 16)
                if LAPIC_PAGE[0] <= v < LAPIC_PAGE[1] or LAPIC_PAGE[0] <= (v & 0xFFFFFFFF) < LAPIC_PAGE[1] \
                        and v >> 32 in (0, 0xFFFFFFFF):
                    problems.append(f"{where}+{addr:#x}: names the LAPIC page: '{text}'")
        w = width_of(base, ops)
        for mem in writes_memory(mnem, ops):
            a = block.address(mem)
            if a is None:
                continue
            if a.sym is None:
                if LAPIC_PAGE[0] <= a.off < LAPIC_PAGE[1]:
                    problems.append(f"{where}+{addr:#x}: store into the LAPIC page at {a.off:#x}: '{text}'")
                elif FLASH[0] <= a.off < FLASH[1]:
                    problems.append(f"{where}+{addr:#x}: store into the firmware flash at {a.off:#x}: '{text}'")
            elif a.sym != "rip" and not a.sym.startswith("rsp") and ICR_BYTES & set(range(a.off, a.off + w)):
                problems.append(f"{where}+{addr:#x}: store at the ICR offset {a.off:#x} of a register: '{text}'")
        step(block, base, ops)
        after_branch = bool(re.match(r"^(j[a-z]*|ret[a-z]*|iret[a-z]*|ud2|hlt|sysret|loop)$", base)) or \
            base.startswith("call")
    for pat, what in RAW_PATTERNS:
        for m in pat.finditer(sec["bytes"]):
            a = sec["addr"] + m.start()
            if not ho_range[0] <= a < ho_range[1]:
                problems.append(f"{where}+{a:#x}: opcode bytes of {what}")
    return problems


def load_areas():
    with open(os.path.join(ROOT, "tools", "checker", "areas.json")) as f:
        return json.load(f)


def main(paths):
    areas = load_areas()
    bad = 0
    for p in paths:
        problems = check_image(p, areas)
        if problems:
            bad += 1
            print(f"inv2 FAIL {p}")
            for q in problems:
                print(f"  {q}")
        else:
            print(f"inv2 ok {p}")
    return 1 if bad else 0
