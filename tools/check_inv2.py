#!/usr/bin/env python3
"""Invariant 2 of the design (section 6.7): only the accepted handoff code may
start or stop CPUs, move the local APIC or enter virtualisation modes.

For every kernel image given on the command line this check proves, from the
bytes of the image alone:

  1. the image carries a .handoff section whose bytes are exactly the accepted
     handoff blob (SHA-256 pinned in shared/handoff/ACCEPTED);
  2. outside .handoff no instruction is a VMX, SVM or SMX (GETSEC) instruction;
  3. outside .handoff every WRMSR loads ECX from an immediate on the allow
     list (only IA32_EFER), so IA32_APIC_BASE (0x1B) and the x2APIC ICR
     (0x830) are never written;
  4. outside .handoff no instruction names the xAPIC ICR (0xFEE00300,
     0xFEE00310) or stores through a 0x300/0x310 displacement, the two ways
     an INIT or SIPI could be sent through the memory-mapped APIC.

Images are disassembled with objdump (binutils of the stand). Executable bytes
that objdump cannot decode are also scanned for the opcode bytes of the
forbidden instruction families. Exit status 0 means every image passes.
"""
import hashlib
import os
import re
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ALLOWED_MSRS = {0xC0000080: "IA32_EFER"}
FORBIDDEN_MNEMONICS = {
    # VMX
    "vmxon", "vmxoff", "vmlaunch", "vmresume", "vmcall", "vmptrld", "vmptrst",
    "vmread", "vmwrite", "vmclear", "invept", "invvpid", "vmfunc",
    # SVM
    "vmrun", "vmload", "vmsave", "vmmcall", "stgi", "clgi", "skinit", "invlpga",
    # SMX
    "getsec",
}
ICR_ADDRS = {0xFEE00300, 0xFEE00310}
# opcode byte sequences of the forbidden families, for the raw scan
RAW_PATTERNS = [
    (re.compile(rb"\x0f\x01[\xc1-\xc4]"), "VMX (0F 01 C1..C4)"),
    (re.compile(rb"\x0f\x01[\xd8-\xdf]"), "SVM (0F 01 D8..DF)"),
    (re.compile(rb"\x0f\x37"), "GETSEC (0F 37)"),
]


def elf_sections(data):
    if data[:4] != b"\x7fELF" or data[4] != 2:
        raise ValueError("not an ELF64 file")
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x3A)
    hdrs = []
    for i in range(shnum):
        name, typ, flags, addr, off, size = struct.unpack_from("<IIQQQQ", data, shoff + i * shentsize)
        hdrs.append((name, typ, flags, addr, off, size))
    strtab = hdrs[shstrndx]
    out = []
    for name, typ, flags, addr, off, size in hdrs:
        n = data[strtab[4] + name:data.index(b"\0", strtab[4] + name)].decode()
        body = data[off:off + size] if typ != 8 else b""  # SHT_NOBITS has no bytes
        out.append({"name": n, "type": typ, "flags": flags, "addr": addr, "size": size, "bytes": body})
    return out


def accepted_hash():
    with open(os.path.join(ROOT, "shared", "handoff", "ACCEPTED")) as f:
        return f.read().split()[0]


def disassemble(path, section):
    r = subprocess.run(["objdump", "-d", "-w", "--no-show-raw-insn", "-M", "att", "-j", section, path],
                       capture_output=True, text=True, check=True)
    for line in r.stdout.splitlines():
        m = re.match(r"\s*([0-9a-f]+):\s+(.*)$", line)
        if m:
            yield int(m.group(1), 16), m.group(2).strip()


def check_section(path, sec, problems):
    window = []  # recent instructions, to find the ECX value of a WRMSR
    for addr, text in disassemble(path, sec["name"]):
        mnem = text.split()[0] if text else ""
        if mnem in FORBIDDEN_MNEMONICS:
            problems.append(f"{sec['name']}+{addr:#x}: forbidden instruction '{text}'")
        if mnem == "wrmsr":
            ecx = None
            for prev in reversed(window):
                m = re.match(r"mov\s+\$(0x[0-9a-f]+|\d+),%(e|r)cx$", prev)
                if m:
                    ecx = int(m.group(1), 0)
                    break
                if re.search(r"%(e|r)?cx\b|%cl\b|\bcall|\bjmp|\bret", prev):
                    break
            if ecx not in ALLOWED_MSRS:
                what = "unknown MSR" if ecx is None else f"MSR {ecx:#x}"
                problems.append(f"{sec['name']}+{addr:#x}: wrmsr to {what} (allowed: "
                                + ", ".join(f"{k:#x} {v}" for k, v in ALLOWED_MSRS.items()) + ")")
        for imm in re.findall(r"0x[0-9a-f]+", text):
            if int(imm, 16) in ICR_ADDRS:
                problems.append(f"{sec['name']}+{addr:#x}: names the APIC ICR: '{text}'")
        if re.match(r"mov[lq]?\s+\S+,\s*0x3[01]0\(%", text):
            problems.append(f"{sec['name']}+{addr:#x}: store at ICR offset: '{text}'")
        window = (window + [text])[-8:]
    for pat, what in RAW_PATTERNS:
        for m in pat.finditer(sec["bytes"]):
            problems.append(f"{sec['name']}+{sec['addr'] + m.start():#x}: opcode bytes of {what}")


def check_image(path):
    problems = []
    data = open(path, "rb").read()
    secs = elf_sections(data)
    want = accepted_hash()
    ho = [s for s in secs if s["name"] == ".handoff"]
    if len(ho) != 1:
        problems.append("no single .handoff section")
    else:
        got = hashlib.sha256(ho[0]["bytes"]).hexdigest()
        if got != want:
            problems.append(f".handoff is {got}, not the accepted blob {want}")
    for s in secs:
        if s["flags"] & 0x4 and s["name"] != ".handoff" and s["type"] != 8:
            check_section(path, s, problems)
    return problems


def main(paths):
    if not paths:
        sys.exit("usage: check_inv2.py IMAGE...")
    bad = 0
    for p in paths:
        problems = check_image(p)
        if problems:
            bad += 1
            print(f"inv2 FAIL {p}")
            for q in problems:
                print(f"  {q}")
        else:
            print(f"inv2 ok {p}")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main(sys.argv[1:])
