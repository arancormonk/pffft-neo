#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""Check the instruction-set contract of a baseline x86-64 build.

The 8-lane AVX2 backend (functions named pffft_w8_* or w8_*) and the
4-lane transforms with FMA (pffft_v3_*) only run after the CPU
check; everything else must run on any x86-64 CPU. Below, "the 8-lane
backend" means both, except where the align rule says otherwise. For each
function of the given objects, archives or binaries (disassembled with GNU
objdump -d -r -w; ELF and PE/COFF), three rules are checked:

isa         Outside the 8-lane backend only baseline x86-64 (SSE2)
            instructions. Inside it only the extensions the CPU probe
            checks: the PFFFT_X86_WIDE_ISA_* entries of src/pffft_cpu_x86.h
            (fma is left out with --no-fma). VEX, EVEX and XOP are told
            apart by their encoding, so VEX-encoded BMI (andn, shlx, ...)
            is caught; legacy-encoded extensions (SSE3..SSE4.2, POPCNT,
            LZCNT, TZCNT, MOVBE, ...) by mnemonic.
align       Every instruction that requires an aligned memory operand, in
            the 8-lane functions proper (pffft_w8_*, w8_*), and every 32- or
            64-byte one anywhere, must
            provably access an aligned address: a stack slot whose offset
            is known modulo 32 (tracked from rsp = 8 mod 16 at entry), or
            RIP-relative data whose section alignment and offset (with the
            relocation applied) suffice. Anything else is reported, also
            an address with a segment's base (FS, GS), an absolute one, and
            one that a relocation sets otherwise. Nothing is known where
            other code enters a function behind its start.
transition  In the 8-lane backend: no legacy-SSE instruction, no call or
            tail jump to other code and no return to other code while the
            upper halves of the ymm registers may be dirty. Interprocedural:
            the state flows through calls between 8-lane functions, and a
            function reached by a tail jump returns where the one that
            jumped to it would. Calls and jumps are checked where they go,
            in an object where their relocations say, not only where objdump
            shows them.

A fourth, decode, makes the others sound: bytes objdump cannot decode, and
branches and jump tables to an address inside a function that is not the
start of an instruction it decoded (code hidden in another instruction's
bytes), are findings. An indirect jump counts as a local jump table only when
the dispatch is proven (a bounds check, the table's address, the load and the
jump register, in a straight line no branch from any function enters); its
entries are read from the relocations or the image. A proven dispatch is a
finding where the code may not follow the proof: a jump table enters it
behind its first instruction, or it loads from another address, or has
another bound, than the one read (table_findings()). Proven or not, an
indirect jump is followed to every start of a block in its function and to
all that the function's jump tables name (table_entries(), with its limits).
Not so for an ELF object in which an allocated section has the name of another
section (clang -fno-unique-section-names), which objdump does not tell apart:
there the audit reads jump tables for the proofs only, and follows a branch to
the place that its relocation gives only to find returns.

The proof of a dispatch and the stack tracking of the align rule use one
model of the registers each instruction writes, implicit writes included
(written()); an instruction it does not know invalidates the proof and
everything tracked. Conditional branches out of a function are tail exits on
their taken edge.

Code at an address with several names (identical functions folded by the
linker, aliases) is 8-lane code for the isa rule only if all of its names
are, and is checked by the other rules if any is.

--wide-tu also allows the rest of x86-64-v3 in the 8-lane backend, which MSVC
compiles with /arch:AVX2 as its own translation unit.
--skip-empty skips objects without machine code: MSVC /GL ones and LLVM
bitcode (LTO), recognised by their headers; one file must still hold machine
code unless --all-il-ok (the linked image is audited instead).
--map audits a linked MSVC image (exe or DLL, which carry no symbols) by the
functions of its linker map whose Lib:Object matches --map-objects, or with
--map-library FILE those of the members of the library file FILE (which the
map names without its last extension; compared as text, case ignored) and of
objects outside a library; with LTCG this is the only way to see the generated code. Only the instructions
reachable from a function's entry are checked (MSVC puts jump tables into
the code). --require names functions that must be among those audited;
--require-unless-ltcg names more, unless an object of --ltcg-objects (the
library's objects) holds no machine code (link-time code generation may
inline them); without link-time code generation only the functions of those
objects (by their file names, and within the selection of --map-objects or
--map-library) are audited (not all the code they call: MSVC may pick the copy of
an inline CRT helper, such as printf, from another object; the object audit
covers the library's own code). --require-if-v3 names more where the audited
files hold the marker "pffft-v3-copy:used" of pffft.c (MSVC builds whose
pffft.c uses the 4-lane FMA copy: its baseline code is not fused).
--require-wide needs some 8-lane function (pffft_w8_*, w8_*) among them.
--wide-object names MSVC's object of src/pffft_wide_tu.c: holding the marker
"pffft-w8-object:disabled" (it compiled no 8-lane backend: PFFFT_DISABLE_WIDE,
an MSVC older than the backend needs, no SSE backend) and no machine code, it
is skipped where it is among the files, and --require-if-wide's names are
not required; otherwise it is audited as the others, and those names are
required. --require-if-wide needs --wide-object.
--v3-object names the object of src/pffft_v3_tu.c among the files: without
the marker "pffft-v3-copy:built" (it compiled no copy) and without machine
code (no section of code with bytes) it is skipped, as a unit of data only;
otherwise it is audited as the others.

--lto-image names a program linked with the library (GCC, Clang; the files are
its archive), or with @FILE the file that holds its path. Where a member of the archive holds its code for link-time
optimization (GCC's .gnu.lto_* sections, LLVM bitcode, LLVM's .llvm.lto
section), the linker generates the program's code, whatever machine code the
members hold too. The program is then audited as well, on its own: its own ISA
record, and the functions of --require in it. The archive is audited as without
the option, and must hold those functions too, where each of those members
holds machine code (fat objects); else without the ones that do not. The
records are checked in all of it. Without such a member the program is not read.

The library records how its baseline code was compiled (src/pffft_common.c):
the string "pffft-isa-x86-64:baseline" or "pffft-isa-x86-64:above-baseline"
in its data, followed in the same string by ",fma=on" or ",fma=off" (whether
the library may use FMA: PFFFT_DISABLE_FMA). A record without that part fails
the audit (incomplete), as do conflicting ones, malformed records of any kind
(pffft-isa-x86-64:, pffft-w8-object:, pffft-v3-copy: with a value not of
their kind) and an object of --wide-object with more than one record of its
own, all checked before the audit decides anything from them; with ",fma=off", or where an
object of --wide-object holds "pffft-w8-object:fma=off" (MSVC's 8-lane
object, whose record the audit reads where pffft_common.c's is out of reach
under LTCG; such an object with code must hold its fma=on or fma=off), FMA
is rejected in the 8-lane backend as with --no-fma. The audit exits 77 (skipped) where the files carry the second,
a build for a later instruction set, and fails where they carry neither,
unless one of them is an object without machine code (/GL, LLVM bitcode):
then the audit of the linked image checks the marker. With the environment
variable PFFFT_REQUIRE_ISA_AUDIT=1 (the CI jobs that build for baseline
x86-64) the second fails too. --expect-marker VALUE only checks that the
files carry that marker: baseline or above-baseline, fma=on or fma=off, or a
whole record (baseline,fma=off); it needs no disassembler.
--no-transitions skips the third rule, a performance rule, for unoptimized
builds (MSVC /Od compiles scalar code with legacy SSE encodings).

Only meaningful for builds configured for the baseline ISA
with baseline compiler flags; a host-tuned build may use AVX throughout.
The exemption is by name: code that runs before the CPU check must not use
the 8-lane prefixes.

usage: check_isa_baseline.py [--objdump PATH] [--no-fma] [--no-transitions] [--wide-tu]
                             [--skip-empty [--all-il-ok]] [--map MAP [--map-objects REGEX]]
                             [--require NAME,...] [--require-unless-ltcg NAME,...
                             --ltcg-objects FILE;...] [--require-if-v3 NAME,...]
                             [--v3-object FILE]... [--map-library FILE]
                             [--require-if-wide NAME,... --wide-object FILE]...
                             [--lto-image FILE|@FILE] [--require-wide] FILE...
       check_isa_baseline.py --self-test --cc CC [--cc-arg ARG]... [--objdump PATH]
                             [--linker LINK]
       (exit status 1 on findings or when a file holds no functions)
       --self-test with --linker (link.exe or lld-link, COFF fixtures) also
       links each fixture into a DLL and audits it by its map.
"""
import collections
import contextlib
import io
import os
import re
import shutil
import subprocess
import sys
import tempfile

# the 8-lane backend, and the 4-lane transforms with FMA (pffft_v3_tu.c,
# whose functions are all named pffft_v3_*, without a short form): both
# run only after the CPU check
W8_PREFIXES = ("pffft_w8_", "w8_")
V3_PREFIXES = ("pffft_v3_",)
WIDE_PREFIXES = W8_PREFIXES + V3_PREFIXES
HERE = os.path.dirname(os.path.abspath(__file__))
CPU_HEADER = os.path.join(HERE, "..", "src", "pffft_cpu_x86.h")


def wide(name):
    """code that runs only after the CPU check (8-lane or 4-lane FMA)"""
    return name.startswith(WIDE_PREFIXES)


def w8(name):
    """the 8-lane backend"""
    return name.startswith(W8_PREFIXES)


# ---------------------------------------------------------------------------
# instruction classification

LEGACY_PREFIXES = {0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65, 0x66, 0x67, 0xF0, 0xF2, 0xF3}
MNEMONIC_PREFIXES = {"notrack", "bnd", "rep", "repz", "repnz", "repe", "repne", "lock",
                     "data16", "addr32", "cs", "ds", "ss", "es", "fs", "gs", "{vex}", "{vex3}",
                     "{evex}", "rex", "rex.w", "rex.b", "rex.x", "rex.r"}

# legacy (non-VEX) encodings beyond x86-64's SSE2 baseline
LEGACY_EXT = {
    "sse3": {"addsubpd", "addsubps", "haddpd", "haddps", "hsubpd", "hsubps", "lddqu",
             "movddup", "movshdup", "movsldup", "fisttp", "fisttps", "fisttpl", "fisttpll",
             "monitor", "mwait"},
    "ssse3": {"pabsb", "pabsw", "pabsd", "palignr", "phaddw", "phaddd", "phaddsw", "phsubw",
              "phsubd", "phsubsw", "pmaddubsw", "pmulhrsw", "pshufb", "psignb", "psignw",
              "psignd"},
    "sse4.1": {"blendpd", "blendps", "blendvpd", "blendvps", "dppd", "dpps", "extractps",
               "insertps", "movntdqa", "mpsadbw", "packusdw", "pblendvb", "pblendw", "pcmpeqq",
               "pextrb", "pextrd", "pextrq", "phminposuw", "pinsrb", "pinsrd", "pinsrq",
               "pmaxsb", "pmaxsd", "pmaxud", "pmaxuw", "pminsb", "pminsd", "pminud", "pminuw",
               "pmuldq", "pmulld", "ptest", "roundpd", "roundps", "roundsd", "roundss"},
    "sse4.2": {"pcmpestri", "pcmpestrm", "pcmpistri", "pcmpistrm", "pcmpgtq", "crc32",
               "crc32b", "crc32w", "crc32l", "crc32q"},
    "popcnt": {"popcnt", "popcntw", "popcntl", "popcntq"},
    "lzcnt": {"lzcnt", "lzcntw", "lzcntl", "lzcntq"},
    "bmi1": {"tzcnt", "tzcntw", "tzcntl", "tzcntq"},
    "movbe": {"movbe", "movbew", "movbel", "movbeq"},
    "adx": {"adcx", "adox", "adcxl", "adcxq", "adoxl", "adoxq"},
    "aes": {"aesenc", "aesenclast", "aesdec", "aesdeclast", "aesimc", "aeskeygenassist"},
    "pclmul": {"pclmulqdq", "pclmullqlqdq", "pclmulhqlqdq", "pclmullqhqdq", "pclmulhqhqdq"},
    "sha": {"sha1rnds4", "sha1nexte", "sha1msg1", "sha1msg2", "sha256rnds2", "sha256msg1",
            "sha256msg2"},
    "xsave": {"xsave", "xsave64", "xrstor", "xrstor64", "xsetbv"},
    # separate CPUID bits (leaf 0Dh, subleaf 1), which the probe does not check
    "xsaveopt": {"xsaveopt", "xsaveopt64"},
    "xsavec": {"xsavec", "xsavec64"},
    "xsaves": {"xsaves", "xsaves64", "xrstors", "xrstors64"},
    "cx16": {"cmpxchg16b"},
    "prfchw": {"prefetchw"},
    "rdrand": {"rdrand"}, "rdseed": {"rdseed"},
}
LEGACY_EXT_PREFIX = {"pmovsx": "sse4.1", "pmovzx": "sse4.1"}
BMI1_VEX = {"andn", "bextr", "blsi", "blsmsk", "blsr"}
BMI2_VEX = {"bzhi", "mulx", "pdep", "pext", "rorx", "sarx", "shlx", "shrx"}
# VEX-encoded instructions that need a CPUID bit other than AVX/AVX2/FMA
VEX_OTHER = (("vcvtph2ps", "f16c"), ("vcvtps2ph", "f16c"), ("vaes", "vaes"),
             ("vpclmul", "pclmul"), ("vgf2p8", "gfni"), ("vpdpb", "avxvnni"),
             ("vpdpw", "avxvnni"), ("vpmadd52", "avxifma"), ("vcvtne", "avxneconvert"),
             ("vbcstne", "avxneconvert"), ("vsha512", "sha512"), ("vsm3", "sm3"),
             ("vsm4", "sm4"))
FMA3 = re.compile(r"^vf(n?)m(add|sub|addsub|subadd)(132|213|231)")
FMA4 = re.compile(r"^vf(n?)m(add|sub|addsub|subadd)(ps|pd|ss|sd)$")


def encoding(code):
    i = 0
    while i < len(code) and code[i] in LEGACY_PREFIXES:
        i += 1
    if i < len(code) and 0x40 <= code[i] <= 0x4F:
        i += 1
    if i >= len(code):
        return "legacy"
    b = code[i]
    # in 64-bit mode C4/C5 are always VEX and 62 always EVEX
    if b in (0xC4, 0xC5):
        return "vex"
    if b == 0x62:
        return "evex"
    if b == 0x8F and i + 1 < len(code) and ((code[i + 1] >> 3) & 7) != 0:
        return "xop"
    return "legacy"


def extension(insn):
    """the CPUID feature an instruction needs beyond SSE2, or None"""
    enc, m = insn.enc, insn.mnem
    if enc == "evex":
        return "avx512"
    if enc == "xop":
        return "xop"
    if enc == "vex":
        if m in BMI1_VEX:
            return "bmi1"
        if m in BMI2_VEX:
            return "bmi2"
        if FMA3.match(m):
            return "fma"
        if FMA4.match(m):
            return "fma4"
        for prefix, feature in VEX_OTHER:
            if m.startswith(prefix):
                return feature
        if not m.startswith("v"):
            return "vex-other"      # mask registers (AVX-512), AMX, ...
        return "avx"                # AVX and AVX2 are not told apart
    for feature, names in LEGACY_EXT.items():
        if m in names:
            return feature
    for prefix, feature in LEGACY_EXT_PREFIX.items():
        if m.startswith(prefix):
            return feature
    return None


def wide_features(header, fma, tu=False):
    """the extensions the probe checks, from the PFFFT_X86_WIDE_ISA table
    (with tu, also the entries for MSVC's /arch:AVX2 translation unit)"""
    text = open(header).read()
    names = re.findall(r'PFFFT_X86_WIDE_ISA_ENTRY\(\s*"([a-z0-9.]+)"', text)
    if tu:
        names += re.findall(r'PFFFT_X86_WIDE_ISA_TU_ENTRY\(\s*"([a-z0-9.]+)"', text)
    if not names:
        raise SystemExit(f"{header}: no PFFFT_X86_WIDE_ISA_ENTRY found")
    feats = set(names)
    if "avx2" in feats:
        feats.add("avx")
    if not fma:
        feats.discard("fma")
    return feats


# registers
XMM = re.compile(r"%xmm\d+")
YMM = re.compile(r"%[yz]mm\d+")
GPR64 = {"rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp", "r8", "r9", "r10", "r11",
         "r12", "r13", "r14", "r15"}
GPR_ALIAS = {}
for _r in ("ax", "bx", "cx", "dx", "si", "di", "bp", "sp"):
    GPR_ALIAS["e" + _r] = "r" + _r
    GPR_ALIAS[_r] = "r" + _r
for _n in range(8, 16):
    for _s in ("d", "w", "b"):
        GPR_ALIAS[f"r{_n}{_s}"] = f"r{_n}"
for _r, _b in (("al", "rax"), ("bl", "rbx"), ("cl", "rcx"), ("dl", "rdx"), ("sil", "rsi"),
               ("dil", "rdi"), ("bpl", "rbp"), ("spl", "rsp"), ("ah", "rax"), ("bh", "rbx"),
               ("ch", "rcx"), ("dh", "rdx")):
    GPR_ALIAS[_r] = _b
for _r in GPR64:
    GPR_ALIAS[_r] = _r
MEM = re.compile(r"(?:%[a-z]s:)?(-?0x[0-9a-f]+|-?\d+)?\((%[a-z0-9]+)?(?:,(%[a-z0-9]+)(?:,(\d))?)?\)")
# an address that has a base of its own (FS, GS), and one that is a
# displacement alone, which MEM does not match
SEGMENT = re.compile(r"%[fg]s:")
ABSOLUTE = re.compile(r"(?:^|,)(?:%[a-z]s:)?-?(?:0x[0-9a-f]+|\d+)(?:,|$)")

ALIGNED_VEX = {"vmovaps", "vmovapd", "vmovdqa", "vmovdqa32", "vmovdqa64", "vmovntps",
               "vmovntpd", "vmovntdq", "vmovntdqa"}
UNALIGNED_LEGACY = {"movups", "movupd", "movdqu", "lddqu", "movss", "movsd", "movd", "movq",
                    "movlps", "movhps", "movlpd", "movhpd", "movddup", "cvtps2pd",
                    "cvtdq2pd", "comiss", "comisd", "ucomiss", "ucomisd", "insertps",
                    "extractps", "maskmovdqu", "movnti", "ldmxcsr", "stmxcsr", "pinsrw",
                    "pinsrb", "pinsrd", "pinsrq", "pextrw", "pextrb", "pextrd", "pextrq",
                    "cvtpi2ps", "cvtpi2pd", "cvtps2pi", "cvttps2pi", "cvtpd2pi", "cvttpd2pi"}


def alignment_required(insn):
    """bytes of alignment the memory operand must have, or 0"""
    if insn.mem is None and not ABSOLUTE.search(insn.ops):
        return 0
    m = insn.mnem
    if insn.enc in ("vex", "evex"):
        if m in ALIGNED_VEX:
            if "%zmm" in insn.ops:
                return 64
            return 32 if "%ymm" in insn.ops else 16
        return 0
    if not XMM.search(insn.ops):
        return 0
    if m in UNALIGNED_LEGACY or m.startswith(("pmovsx", "pmovzx", "cvtsi2s", "cvtss2", "cvtsd2",
                                              "cvttss2", "cvttsd2", "prefetch")):
        return 0
    if not m.startswith("p") and (m.endswith("ss") or m.endswith("sd")):
        return 0          # scalar single/double: 32- or 64-bit operand
    return 16             # packed SSE with a 128-bit memory operand


# ---------------------------------------------------------------------------
# objdump parsing

class Insn:
    __slots__ = ("addr", "code", "text", "mnem", "ops", "enc", "relocs", "target",
                 "target_name", "mem", "size", "bad")

    def __init__(self, addr, code, text):
        self.addr, self.code, self.text = addr, code, text
        self.size = len(code)
        self.relocs = []
        body = text.split("#", 1)[0]
        tokens = body.split()
        while tokens and tokens[0].lower() in MNEMONIC_PREFIXES:
            tokens.pop(0)
        self.mnem = tokens[0].lower() if tokens else ""
        self.ops = " ".join(tokens[1:])
        self.enc = encoding(code)
        self.target = self.target_name = None
        t = re.match(r"^([0-9a-f]+) <([^>+]+)(\+0x[0-9a-f]+)?>", self.ops)
        if t:
            self.target = int(t.group(1), 16)
            self.target_name = t.group(2) if t.group(3) is None else None
        elif re.fullmatch(r"(0x)?[0-9a-f]+", self.ops) and (self.mnem.startswith(("j", "loop", "call"))):
            self.target = int(self.ops, 16)
        mm = MEM.search(self.ops)
        self.mem = mm.groups() if mm and "(" in self.ops else None
        # bytes objdump could not decode (or only as data)
        self.bad = self.mnem in ("(bad)", ".byte", ".word", ".long", ".quad") or "(bad)" in body


class Function:
    def __init__(self, unit, section, name, addr, aliases=()):
        self.unit, self.section, self.addr = unit, section, addr
        names = sorted(set(aliases) | {name})
        # the name findings are reported under: a baseline one if any
        self.name = next((n for n in names if not wide(n)), names[0]) if len(names) > 1 else name
        self.aliases = names
        self.section_number = None       # COFF objects: from the symbol table
        self.end = None                  # the end of its bytes (set by the parsers)
        self.insns = []

    @property
    def wide_isa(self):
        """may use the 8-lane backend's extensions: only if no baseline code
        can reach it under another name"""
        return all(wide(n) for n in self.aliases)

    @property
    def w8_flow(self):
        """8-lane code for the alignment rule: its 16-byte aligned accesses
        must be proven too (the 4-lane code's go through the caller's
        pointers, which the API promises to align to 16 bytes)"""
        return any(w8(n) for n in self.aliases)

    @property
    def wide_flow(self):
        """8-lane code for the alignment and transition rules"""
        return any(wide(n) for n in self.aliases)

    def span_end(self):
        if self.end is not None:
            return self.end
        return self.insns[-1].addr + self.insns[-1].size if self.insns else self.addr


INSN = re.compile(r"^\s*([0-9a-f]+):\t((?:[0-9a-f]{2} )+)\s*\t?(.*)$")
RELOC_INLINE = re.compile(r"\t([0-9a-f]+): ((?:R_X86_64|IMAGE_REL_AMD64)_[A-Z0-9_]+)\t(\S+)")
RELOC_LINE = re.compile(r"^\s+([0-9a-f]+): ((?:R_X86_64|IMAGE_REL_AMD64)_[A-Z0-9_]+)\t(\S+)")


# the environment of the binutils this script parses: their messages and
# headers in the C locale, whatever the caller's locale (LANGUAGE, which
# overrides LC_ALL for messages in GNU gettext, unset)
TOOL_ENV = {k: v for k, v in os.environ.items() if k != "LANGUAGE"}
TOOL_ENV["LC_ALL"] = "C"


def file_header(line):
    """the object or archive member that an objdump 'file format' header
    line names, or None; a member's name may start with whitespace"""
    m = re.match(r"^(.+?):\s+file format \S+$", line)
    return m.group(1) if m else None


def run(objdump, *args):
    return subprocess.run([objdump, *args], check=True, capture_output=True, text=True, env=TOOL_ENV).stdout


def unit_key(seen, name):
    """the unit of an objdump 'file format' header: (name, occurrence), the
    member's name and its count among the members of that name in one
    archive (a CMake unity build names the object of every target
    unity_0_c.c.o); a file of its own is (path, 1). Every parser counts the
    headers of its own objdump run in a dictionary 'seen' of its own, so
    that all give a member one key."""
    n = seen.get(name, 0) + 1
    seen[name] = n
    return (name, n)


def objdump_header(objdump, path):
    """the 'file format' of every object of objdump -f's output, and the
    words of their flags lines: from those fields only, not from the whole
    output, whose paths may contain any word"""
    out = run(objdump, "-f", path)
    formats = re.findall(r":\s+file format (\S+)$", out, re.M)
    flags = set()
    for m in re.finditer(r"flags 0x[0-9a-f]+:\n(.*)$", out, re.M):
        flags.update(w.strip() for w in m.group(1).split(","))
    return formats, flags


def split_symbol(s):
    """'sym+0x10' / 'sym-0x4' -> (sym, addend)"""
    m = re.match(r"^(.+?)([+-]0x[0-9a-f]+)?$", s)
    return m.group(1), int(m.group(2), 16) if m.group(2) else 0


def parse(objdump, path):
    """[Function], per-unit symbol and section tables"""
    funcs, unit, section, cur, seen = [], (path, 1), None, None, {}
    for line in run(objdump, "-d", "-r", "-w", path).splitlines():
        name = file_header(line)
        if name is not None:
            unit = unit_key(seen, name); cur = None; continue
        m = re.match(r"^Disassembly of section (\S+):$", line)
        if m:
            section = m.group(1); cur = None; continue
        m = re.match(r"^([0-9a-f]+) <([^>]+)>:$", line)
        if m:
            cur = Function(unit, section, m.group(2), int(m.group(1), 16))
            funcs.append(cur); continue
        if cur is None:
            continue
        r = RELOC_LINE.match(line)
        if r and cur.insns:
            cur.insns[-1].relocs.append((int(r.group(1), 16), r.group(2), *split_symbol(r.group(3))))
            continue
        m = INSN.match(line)
        if not m:
            continue
        text = m.group(3)
        relocs = [(int(a, 16), t, *split_symbol(s)) for a, t, s in RELOC_INLINE.findall(text)]
        text = RELOC_INLINE.sub("", text)
        code = [int(b, 16) for b in m.group(2).split()]
        if not text.strip() and cur.insns:
            # continuation of the previous instruction's bytes
            prev = cur.insns[-1]
            prev.code += code; prev.size = len(prev.code)
            continue
        insn = Insn(int(m.group(1), 16), code, text)
        insn.relocs = relocs
        cur.insns.append(insn)
    return funcs


def msvc_map(path, objects):
    """[(address, [names], selected)] of the function starts of an MSVC or
    lld-link linker map, sorted, and the image's preferred load address.
    Function starts: the symbols flagged 'f'; for objects without such
    flags (clang-cl's, assembly) every symbol in a code section. All names
    at an address are kept (identical COMDAT folding). selected: the
    Lib:Object column of one of them (the rest of its line: a library's
    file name may hold spaces) matches objects, a regex or a function of the
    column."""
    code_sections, entries, base = set(), [], 0
    for line in open(path, errors="replace"):
        m = re.match(r"^\s*Preferred load address is ([0-9a-f]+)", line)
        if m:
            base = int(m.group(1), 16)
        m = re.match(r"^\s*([0-9a-f]{4}):[0-9a-f]{8}\s+[0-9a-f]{8}H\s+\S+\s+CODE\s*$", line)
        if m:
            code_sections.add(int(m.group(1), 16)); continue
        # Rva+Base, then the flag columns, one character each ('f' function,
        # 'i' inline, else blank), then one blank and Lib:Object to the end of
        # the line (a library's name may hold spaces, start with one, or with
        # "f " or "i ")
        m = re.match(r"^\s*([0-9a-f]{4}):[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{8,16}) (f| ) [i ] (.*\S)\s*$", line)
        if m:
            entries.append((int(m.group(1), 16), m.group(2), int(m.group(3), 16), m.group(4) == "f",
                            m.group(5)))
    flagged = {obj for _, _, _, f, obj in entries if f}
    funcs = {}
    for sec, name, a, f, obj in entries:
        if f or (sec in code_sections and obj not in flagged):
            names, sel = funcs.get(a, ([], False))
            hit = objects(obj) if callable(objects) else re.search(objects, obj) is not None
            funcs[a] = (names + [name], sel or hit)
    return sorted((a, names, sel) for a, (names, sel) in funcs.items()), base


def decode_range(objdump, path, start, stop):
    """[Insn] objdump decodes from start (up to stop) in a linked image"""
    out = []
    text = run(objdump, "-d", "-w", f"--start-address={start:#x}", f"--stop-address={stop:#x}", path)
    for line in text.splitlines():
        m = INSN.match(line)
        if not m:
            continue
        code = [int(b, 16) for b in m.group(2).split()]
        if not m.group(3).strip() and out:
            out[-1].code += code; out[-1].size = len(out[-1].code)
            continue
        out.append(Insn(int(m.group(1), 16), code, m.group(3)))
    return out


def decode_mapped(objdump, path, mapped):
    """the selected functions of a symbol-less image, each decoded from its
    own start (data between functions cannot shift the decoding) up to the
    next function of the map"""
    out, unit = [], (path, 1)
    for k, (addr, names, sel) in enumerate(mapped):
        if not sel:
            continue
        end = mapped[k + 1][0] if k + 1 < len(mapped) else addr + 0x100000
        f = Function(unit, ".text", names[0], addr, names)
        f.end = end
        f.insns = decode_range(objdump, path, addr, end)
        if f.insns:
            # the last function's end: what objdump decoded
            if k + 1 == len(mapped):
                f.end = f.insns[-1].addr + f.insns[-1].size
            out.append(f)
    return out


def image_bytes(objdump, path, prefixes):
    """{address: byte} of the sections of a linked image whose names start
    with one of prefixes"""
    out, cur = {}, False
    for line in run(objdump, "-s", path).splitlines():
        m = re.match(r"^Contents of section (\S+):$", line)
        if m:
            cur = m.group(1).startswith(prefixes); continue
        m = re.match(r"^ ([0-9a-f]+) ((?:[0-9a-f]{2,8} ?){1,4})", line)
        if cur and m:
            base, data = int(m.group(1), 16), bytes.fromhex(m.group(2).replace(" ", ""))
            for k, b in enumerate(data):
                out[base + k] = b
    return out


STRING_OPS = {"movsb", "movsw", "movsl", "movsq", "stos", "stosb", "stosw", "stosl", "stosq",
              "lods", "lodsb", "lodsw", "lodsl", "lodsq", "scas", "scasb", "scasw", "scasl",
              "scasq", "cmpsb", "cmpsw", "cmpsl", "cmpsq", "insb", "insw", "insl", "outsb",
              "outsw", "outsl"}
# instructions whose general-purpose register writes are all implicit
IMPLICIT_WRITES = {
    "cpuid": {"rax", "rbx", "rcx", "rdx"}, "rdtsc": {"rax", "rdx"}, "rdtscp": {"rax", "rcx", "rdx"},
    "xgetbv": {"rax", "rdx"}, "rdpmc": {"rax", "rdx"}, "syscall": {"rax", "rcx", "r11"},
    "cqto": {"rdx"}, "cltd": {"rdx"}, "cwtd": {"rdx"}, "cqo": {"rdx"}, "cdq": {"rdx"}, "cwd": {"rdx"},
    "cltq": {"rax"}, "cdqe": {"rax"}, "cwtl": {"rax"}, "cwde": {"rax"}, "cbtw": {"rax"}, "cbw": {"rax"},
    "lahf": {"rax"}, "leave": {"rsp", "rbp"}, "leaveq": {"rsp", "rbp"}, "leavew": {"rsp", "rbp"},
    "pcmpestri": {"rcx"}, "pcmpistri": {"rcx"}, "vpcmpestri": {"rcx"}, "vpcmpistri": {"rcx"},
    "cmpxchg8b": {"rax", "rdx"}, "cmpxchg16b": {"rax", "rdx"},
}
NO_WRITES = {"sahf", "pause", "lfence", "mfence", "sfence", "int3", "ud2", "hlt", "endbr64",
             "clc", "stc", "cld", "std", "cmc", "vzeroupper", "vzeroall", "emms", "ldmxcsr",
             "stmxcsr", "vldmxcsr", "vstmxcsr", "fwait", "wait"}
# exact families (with their operand-size suffixes) whose names are prefixes
# of others: mulx is no mul, popcnt no pop, pushf/popf are
MULX = re.compile(r"^mulx[lq]?$")
MUL_DIV = re.compile(r"^(mul|div|idiv)[bwlq]?$")
IMUL = re.compile(r"^imul[bwlq]?$")
PUSH = re.compile(r"^push(f)?[wlq]?$")
POP = re.compile(r"^pop(f)?[wlq]?$")
# families whose only general-purpose register write is the last operand
WRITES_LAST = re.compile(r"^(mov|lea|add|sub|adc|sbb|and|or|xor|sh[lr]|sa[lr]|ro[lr]|rc[lr]|inc|dec"
                         r"|neg|not|cmov|set|bswap|bextr|bls|bzhi|pdep|pext|sarx|shlx|shrx|lzcnt"
                         r"|tzcnt|popcnt|crc32|bt[crs])")


def written(insn):
    """the general-purpose registers (64-bit names) an instruction may write,
    explicitly or implicitly, or None when that is not known: only the
    families listed here are understood, everything else counts as unknown"""
    m, ops = insn.mnem, split_operands(insn.ops)
    regs = [reg(o) for o in ops if o.startswith("%") and reg(o)]
    if m in IMPLICIT_WRITES:
        return set(IMPLICIT_WRITES[m])
    if m in NO_WRITES or m.startswith(("nop", "prefetch")):
        return set()
    if m in STRING_OPS:
        return {"rdi", "rsi", "rcx", "rax"}
    if m.startswith("loop"):
        return {"rcx"}
    if m.startswith("j") or m in RET:
        return set()                          # control leaves; no register written
    if m.startswith("call"):
        return set(CALLER_SAVED)              # what the callee may change
    if m.startswith(("cmpxchg", "xadd", "xchg")):
        # cmpxchg loads the accumulator on a mismatch; xadd and xchg write both
        return set(regs) | ({"rax"} if m.startswith("cmpxchg") else set())
    if m.startswith(("cmp", "test")) or m in ("bt", "btl", "btq", "btw"):
        return set()
    if MULX.match(m):
        return {r for r in (reg(ops[-1]), reg(ops[-2])) if r}
    if MUL_DIV.match(m) or (IMUL.match(m) and len(ops) == 1):
        return {"rax", "rdx"}
    if PUSH.match(m):
        return {"rsp"}
    if POP.match(m):
        return {"rsp"} | ({reg(ops[0])} if ops and reg(ops[0]) else set())
    if m.startswith(("fnstsw", "fstsw")):
        return {"rax"} if ops and reg(ops[0]) == "rax" else set()
    if m.startswith("f") and not regs:
        return set()                          # x87 arithmetic: no general-purpose register
    if not ops:
        return None
    if WRITES_LAST.match(m) or (m.startswith("imul") and len(ops) >= 2) \
            or m.startswith("v") or XMM.search(insn.ops) or YMM.search(insn.ops):
        r = reg(ops[-1]) if ops[-1].startswith("%") else None
        return {r} if r else set()
    return None


def reg_bits(name):
    """32 or 64 for a general-purpose register operand, else 0"""
    n = name.lstrip("%")
    if re.fullmatch(r"e[a-z]{2}|r\d+d", n):
        return 32
    if re.fullmatch(r"r[a-z]{2}|r\d+", n):
        return 64
    return 0


Dispatch = collections.namedtuple("Dispatch", "lea load count kind check first")


def jump_table_dispatch(f, i, incoming=None):
    """the Dispatch of a proven table dispatch ending in the
    register-indirect jump f.insns[i] (its lea, its load, the number of
    entries, the kind of table, its bounds check, the index of its first
    instruction), or None:

        cmp $N, idx; ja/jae default          (adjacent: the bounds check)
        movslq %eJ, %rI / mov %eJ, %eI       (index extensions, optional)
        lea T(%rip), %rB                     (the table, or MSVC's __ImageBase;
                                              before or after the check)
        movslq (%rB,%rI,4), %rX              kind 'rel': entries target - table
          or mov D(%rB,%rI,4), %eX           kind 'rva': entries are RVAs, D the table's
        add %rB, %rX
        jmp *%rX

    as byte-contiguous instructions no other decoding overlaps, with no
    other write to a register involved, no other branch, and no direct
    branch from anywhere (incoming: the targets of all branches that
    can reach f's code, also from other functions) into the sequence after
    its first instruction. A 32-bit bounds check of a 64-bit index needs an extension
    after it or a 32-bit write of the index (which clears the upper half)
    before it, in the same straight line.

    Not proven: MSVC's unoptimized (/Od) dispatch, which keeps the index in
    a stack slot (cmpl $N, D(%rsp); ja; movslq D(%rsp), %rax). A linked
    image's audit then keeps all of the function, the table after its code
    among it, and audits the table's bytes as reachable instructions: where
    they decode to a finding, the audit fails
    (tests/isa_audit/decode_table_stack_index.S)."""
    jmp = f.insns[i]
    t = jmp.ops.lstrip("*").strip()
    if not (is_jump(jmp) and indirect(jmp) and reg_bits(t) == 64):
        return None
    x, b, idx = reg(t), None, None
    add = load = lea = count = kind = None
    first = check = None
    extended = False
    q = i - 1
    while q >= 0 and i - q <= 24:
        c = f.insns[q]
        m, ops = c.mnem, split_operands(c.ops)
        if count is None and m in ("ja", "jae") and load is not None and idx is not None:
            cmp = f.insns[q - 1] if q > 0 else None
            cops = split_operands(cmp.ops) if cmp is not None else []
            if cmp is None or not cmp.mnem.startswith("cmp") or len(cops) != 2 \
                    or not cops[0].startswith("$") or reg(cops[1]) != idx:
                return None
            check = cmp
            bits = reg_bits(cops[1])
            if bits == 0:
                return None
            n = imm(cops[0][1:])
            count = n + 1 if m == "ja" else n
            if not 0 < count <= 4096:
                return None
            first = q - 1
            if bits == 32 and not extended:
                # the index's last write before the check must be a 32-bit
                # one, which clears the upper half
                r = first - 1
                while r >= 0 and first - r <= 24:
                    c2 = f.insns[r]
                    w2 = written(c2)
                    if is_jump(c2) or c2.mnem.startswith("call") or c2.mnem in RET or w2 is None \
                            or (b is not None and b in w2):
                        return None
                    if idx in w2:
                        ops2 = split_operands(c2.ops)
                        if w2 != {idx} or not ops2 or reg_bits(ops2[-1]) != 32:   # (cltq names none)
                            return None
                        break
                    r -= 1
                else:
                    return None
                first = r
            idx, q = None, first - 1
            if lea is not None:
                break
            continue
        if is_jump(c) or m.startswith("call") or m in RET:
            return None
        w = written(c)
        if w is None:
            return None
        if not w & {r for r in (x, b, idx) if r}:
            q -= 1
            continue
        if add is None:
            if m in ("add", "addq") and len(ops) == 2 and reg(ops[1]) == x and reg_bits(ops[0]) == 64 \
                    and reg_bits(ops[1]) == 64 and reg(ops[0]) != x:
                add, b = c, reg(ops[0])
            else:
                return None
        elif load is None:
            if w != {x} or b in w or not (c.mem and c.mem[1] and c.mem[2] and c.mem[3] == "4") \
                    or reg(c.mem[1]) != b or reg(c.mem[2]) in (b, None):
                return None
            disp = imm(c.mem[0]) if c.mem[0] else 0
            if m in ("movslq", "movsxd") and reg_bits(ops[-1]) == 64 and disp == 0:
                kind = "rel"
            elif m in ("mov", "movl") and reg_bits(ops[-1]) == 32:
                kind = "rva"
            else:
                return None
            load, idx, x = c, reg(c.mem[2]), None
        elif b is not None and b in w:
            if lea is None and w == {b} and m in ("lea", "leaq") and c.mem and c.mem[1] == "%rip" \
                    and not c.mem[2] and reg_bits(ops[-1]) == 64:
                lea, b = c, None
                if count is not None:
                    first = min(first, q)
                    break
            else:
                return None
        elif idx is not None and w == {idx} and count is None:
            # an extension of the index, from itself or another register
            if m in ("cltq", "cdqe"):
                extended = True
            elif len(ops) == 2 and reg_bits(ops[0]) == 32 and (
                    (m in ("movslq", "movsxd") and reg_bits(ops[1]) == 64)
                    or (m in ("mov", "movl") and reg_bits(ops[1]) == 32)):
                idx, extended = reg(ops[0]), True
            else:
                return None
        else:
            return None
        q -= 1
    if count is None or lea is None or first is None:
        return None
    # one decoding: the sequence is byte-contiguous and no other decoded
    # instruction overlaps any of its bytes (a linked image keeps alternative
    # decodings side by side)
    if any(f.insns[r].addr + f.insns[r].size != f.insns[r + 1].addr for r in range(first, i)):
        return None
    lo, hi = f.insns[first].addr, jmp.addr + jmp.size
    if any(insn.addr < hi and insn.addr + insn.size > lo
           for r, insn in enumerate(f.insns) if not first <= r <= i):
        return None
    # nothing may enter the sequence after its first instruction
    targets = incoming if incoming is not None else \
        {insn.target for insn in f.insns if insn.target is not None and branch_reloc(insn) is None}
    if any(f.insns[r].addr in targets for r in range(first + 1, i + 1)):
        return None
    return Dispatch(lea, load, count, kind, check, first)


class Context:
    """what jump tables are resolved from: kind 'elf-object' (syms, drel),
    'coff-object' (coff), 'image' (data: {address: byte}; image_base)"""
    def __init__(self, kind, syms=None, drel=None, coff=None, data=None, image_base=0):
        self.kind, self.syms, self.drel, self.coff = kind, syms or {}, drel or {}, coff
        self.data, self.image_base = data or {}, image_base
        self.incoming = None          # {code_key(f): set of branch targets}

    def incoming_for(self, f):
        return None if self.incoming is None else self.incoming.get(code_key(f, self.kind), set())


def code_key(f, kind):
    """the address space of f's code: an image is one, an object has one per section"""
    if kind == "image":
        return (f.unit,)
    return (f.unit, f.section_number if f.section_number is not None else f.section)


def branch_place(f, insn, kind, usyms):
    """(code_key, address) a direct branch or call goes to: where its
    displacement points, and in objects, if that is relocated, where the
    symbol and the addend say (ELF PC32/PLT32, COFF REL32); None where they
    do not. An image's displacements are final, also where it keeps the
    relocations (--emit-relocs)."""
    nxt = insn.addr + insn.size
    for off, rtype, sym, addend in insn.relocs if kind != "image" else ():
        if not insn.addr < off < nxt:
            continue
        if sym not in usyms:
            return None
        sec, value = usyms[sym]
        if rtype.startswith("IMAGE_REL_AMD64_REL32"):
            k = int(rtype[-1]) if rtype[-2] == "_" else 0
            return (f.unit, sec), value + (insn.target - nxt) + nxt - off - 4 - k
        if rtype in ("R_X86_64_PC32", "R_X86_64_PLT32"):
            return (f.unit, sec), value + addend + nxt - off
        return None
    return code_key(f, kind), insn.target


def incoming_targets(funcs, kind, syms=None):
    """{code_key: addresses some direct branch or call goes to}, from every
    function (branch_place(); not into an ELF section whose name starts
    without a dot from another section, as syms lacks its symbols: tables())"""
    out = {}
    for f in funcs:
        usyms = (syms or {}).get(f.unit, {})
        for insn in f.insns:
            if (is_jump(insn) or insn.mnem.startswith("call")) and insn.target is not None:
                place = branch_place(f, insn, kind, usyms)
                if place is not None:
                    out.setdefault(place[0], set()).add(place[1])
    return out


GOT_RELOCS = ("R_X86_64_GOTPCREL", "R_X86_64_GOTPCRELX", "R_X86_64_REX_GOTPCRELX")


def branch_finder(funcs, kind, syms, secs, exact=False):
    """(goes_to, at). at(place): (function, address in it) of a place,
    (code_key, address); goes_to(f, insn): that of the place a branch or call
    goes to, direct or through the GOT entry of a symbol. (None, None) where
    it is not known or in no function: in another object, among others, where
    syms lacks the symbol (tables(): in an ELF section whose name starts
    without a dot), or, unless exact, for what branch_place() does not read:
    ELF relocations of 8 bits, and COFF targets in front of the section,
    which objdump shows without their sign"""
    import bisect
    code = {}
    for f in funcs:
        if f.insns:
            code.setdefault(code_key(f, kind), []).append(f)
    for fs in code.values():
        fs.sort(key=lambda f: f.addr)
    # members of a COFF archive: code by section name, symbols by number
    for unit, d in secs.items():
        for key, name in d.items():
            if isinstance(key, tuple) and key[0] == "name" and (unit, name) in code:
                code.setdefault((unit, key[1]), code[(unit, name)])
    starts = {k: [f.addr for f in fs] for k, fs in code.items()}

    def at(place):
        k, a = place
        n = bisect.bisect_right(starts.get(k, []), a) - 1
        return (code[k][n], a) if n >= 0 and a < code[k][n].span_end() else (None, None)

    def goes_to(f, insn):
        place, usyms = None, syms.get(f.unit, {})
        if insn.target is not None and exact and kind != "image" and branch_reloc(insn) is not None:
            named = named_place(insn, usyms)
            place = named and ((f.unit, named[0]), named[1])
        elif insn.target is not None:
            place = branch_place(f, insn, kind, usyms)
        elif kind != "image" and indirect_exit(insn):
            got = [usyms.get(sym) for _, rtype, sym, _ in insn.relocs if rtype in GOT_RELOCS]
            place = ((f.unit, got[0][0]), got[0][1]) if got and got[0] else None
        return at(place) if place is not None else (None, None)
    return goes_to, at


def named_place(insn, usyms):
    """(section, offset) that the relocated operand of an object's
    instruction names, or None"""
    nxt = insn.addr + insn.size
    for off, rtype, sym, addend in insn.relocs:
        if sym not in usyms:
            return None
        sec, value = usyms[sym]
        if rtype in GOT_RELOCS:
            return sec, value                           # (what the GOT entry points to)
        if rtype.startswith("IMAGE_REL_AMD64"):         # (COFF: the addend is in the instruction)
            size = 8 if rtype == "IMAGE_REL_AMD64_ADDR64" else 4
            addend = int.from_bytes(bytes(insn.code[off - insn.addr:][:size]), "little", signed=True)
        if rtype.startswith("IMAGE_REL_AMD64_REL32"):
            addend += nxt - off - 4 - (int(rtype[-1]) if rtype[-2] == "_" else 0)
        elif rtype in ("R_X86_64_PC32", "R_X86_64_PLT32", "R_X86_64_PC8"):
            addend += nxt - off
        return sec, value + addend
    return None


# the fields of jump tables by their relocation, ELF by name, COFF by number
# (ADDR64, ADDR32, ADDR32NB, REL32, and GNU's relative one of 64 bits): (size,
# and for one relative to the table what its relocation counts from, as an
# offset from the field; None: absolute, or relative to the image)
TABLE_FIELDS = {"R_X86_64_64": (8, None), "R_X86_64_32": (4, None), "R_X86_64_PC32": (4, 0), "R_X86_64_PC64": (8, 0),
                1: (8, None), 2: (4, None), 3: (4, None), 4: (4, 4), 14: (8, 8)}


def table_entries(funcs, ctx, syms, at, dispatches, targets):
    """[(function, instruction, function entered, address in it)]: the code
    that the jump tables of the functions name, and the instruction that
    names the table, whether the jump through it is proven or not.

    A table begins at a place that an instruction names. In an object it goes
    on while its fields are relocated, absolute or relative to its start
    (TABLE_FIELDS); a field that leads out of the object is passed over. In a
    linked program the fields hold their values: there the instruction is a
    lea, and the table goes on while its 32-bit values, relative to its
    start, lead to decoded instructions.

    A proven dispatch says how many fields its table has (dispatches:
    [(function, index of the jump, Dispatch)]); in a linked program its table
    has been read (targets: {(id(function), index of the jump): addresses, or
    None}). Any other table ends at the next place that an instruction names,
    and counts only if it leads into the function that names it, or into a
    part of that (.cold). Otherwise it is another function's, right behind the
    data that the instruction is about, or none: in a linked program other
    data leads to instructions by chance, such as an array of sizes, so that
    there only the entries in the function count.

    Limits. Of a linked program only the tables in .text, .rdata and .rodata
    are read. Of those that no proven dispatch reads, it does not see the
    ones that are relative to the image (MSVC, whose 8-lane and 4-lane FMA
    objects are audited themselves) or absolute (code that is not
    position-independent) or have 64-bit fields (the large code model), nor
    what follows an entry that leads into an instruction or to code that
    nothing else reaches (an image audited by its map). A table that is only
    named by an address in front of it (an index that does not begin at 0) is
    not seen, nor is any in a COFF archive: objdump does not print the addends
    in the fields. The transition rule follows the jump to every block start
    all the same, the align rule only in a function with other entries."""
    insns = {insn.addr for f in funcs for insn in f.insns} if ctx.kind == "image" else ()

    def field(unit, sec, start, o):
        """(size, place) of the field at o of a table that begins at start;
        None behind its end"""
        if ctx.kind == "image":
            v = read32(ctx.data, o, signed=True)
            return (4, ((unit,), start + v)) if v is not None and start + v in insns else None
        if ctx.kind == "coff-object":
            data, relocs = ctx.coff.section(sec) if sec > 0 else (b"", {})
            rtype, sym = relocs.get(o, (None, None))
            size, relative = TABLE_FIELDS.get(rtype, (0, None))
            to, value = ctx.coff.symbols.get(sym, (None, 0))
            addend = int.from_bytes(data[o:o + size], "little", signed=True)
        else:
            rtype, sym, addend = ctx.drel.get(unit, {}).get(sec, {}).get(o, (None, None, 0))
            size, relative = TABLE_FIELDS.get(rtype, (0, None))
            to, value = syms.get(unit, {}).get(sym, (None, 0))
        if relative is not None:
            addend -= relative + o - start
        return (size, ((unit, to), value + addend)) if size else None

    named = {}                      # {(unit, section, offset): [(function, instruction)]}
    for f in funcs:
        for insn in f.insns:
            place = None
            if ctx.kind != "image":
                if insn.relocs and insn.target is None:
                    place = named_place(insn, syms.get(f.unit, {}))
            elif insn.mnem.startswith("lea") and insn.mem and insn.mem[1] == "%rip":
                place = None, insn.addr + insn.size + (imm(insn.mem[0]) if insn.mem[0] else 0)
            if place is not None:
                named.setdefault((f.unit, *place), []).append((f, insn))
    # the lengths of the proven dispatches' tables: not where a relocation
    # sets the bound, nor where a linked program does not hold all fields
    counts = {(id(f), (d.load if d.kind == "rva" else d.lea).addr): d.count for f, i, d in dispatches
              if (targets[id(f), i] is not None if ctx.kind == "image" else not d.check.relocs)}
    inner = {(unit, sec, start + 4 * k) for (unit, sec, start), users in named.items() for f, insn in users
             for k in range(1, counts.get((id(f), insn.addr), 1))}      # (no tables of their own)
    out = [(f, f.insns[i], *at(((f.unit,), a))) for f, i, _ in dispatches if ctx.kind == "image"
           for a in targets[id(f), i] or ()]
    for (unit, sec, start), users in named.items():
        for f, insn in users:
            count, o, entries = counts.get((id(f), insn.addr)), start, []
            if count is not None and ctx.kind == "image" or count is None and (unit, sec, start) in inner:
                continue                                # (read with the dispatch)
            while o == start or (len(entries) < count if count is not None else (unit, sec, o) not in named):
                found = field(unit, sec, start, o)
                if found is None:
                    break
                entries.append(at(found[1]))
                o += found[0]
            if count is None:
                # pointers to other functions are no part of it, but can lie
                # behind it; with none but pointers it is no table
                entries = [(g, a) for g, a in entries if g is not None and (a != g.addr or same_function(f, g))]
                own = [(g, a) for g, a in entries if same_function(f, g)]
                if all(g is f and a == f.addr for g, a in own):
                    continue
                entries = own if ctx.kind == "image" else entries
            out += [(f, insn, g, a) for g, a in entries]
    return [e for e in dict.fromkeys(out) if e[2] is not None]


def same_function(f, g):
    """whether f and g are one function, or parts of one that a compiler split (.cold)"""
    return f.name.split(".cold")[0] == g.name.split(".cold")[0]


def table_findings(kind, dispatches, entries):
    """findings where code may not do what the audit takes for proven of its
    jump tables: a proven dispatch (dispatches: [(function, index of the jump,
    Dispatch)]) that loads from elsewhere than the table's address, or whose
    bound or load has a value that the object does not hold; an entry of any
    table (entries: table_entries()) that enters a proven dispatch behind its
    first instruction, with an index that nothing bounds, or an instruction
    behind its start"""
    out, starts, inside = {}, {}, {}

    def found(f, insn, what):
        out[id(f), insn.addr, what] = ("decode", f, insn, what)

    for f, i, d in dispatches:
        if SEGMENT.search(d.load.ops) or reg_bits(d.load.mem[1]) != 64:
            found(f, f.insns[i], "jump table loaded through a segment or a 32-bit address")
        elif kind != "image" and (d.check.relocs or (d.kind == "rel" and d.load.relocs)):
            found(f, f.insns[i], "jump table whose bound or load a relocation sets")
        inside.update(((id(f), insn.addr), f.insns[i]) for insn in f.insns[d.first + 1:i + 1])
    for f, insn, g, a in entries:
        if id(g) not in starts:
            starts[id(g)] = {x.addr for x in g.insns}
        if a not in starts[id(g)]:
            found(f, insn, f"jump table entry {a:#x}, not the start of a decoded instruction")
        elif (id(g), a) in inside:
            found(g, inside[id(g), a],
                  f"jump table dispatch that a table of {f.name} enters behind its first instruction")
    return list(out.values())


def entered(funcs, goes_to, entries):
    """what enters functions besides their start and their own direct jumps
    (entries: table_entries()):
    {id(function): its instructions that its own jump tables name},
    {id(function): those behind its start that calls enter, jumps and jump
    tables of other functions, or its own jumps where they have a relocation},
    {id(function): [(function, address)], the places in others that its jump
    tables name},
    {id(function)} of those that branches of others or jump tables enter.
    The align rule knows nothing of the second kind. Where a compiler splits
    a function and one part jumps back into another with an aligned frame
    (GCC's .cold parts, above all in profile-guided builds), it so reports
    accesses that are in order."""
    index = {id(f): index_by_addr(f) for f in funcs}
    cases, unknown, parts, reached = {}, {}, {}, {id(g) for f, _, g, _ in entries if g is not f}
    for f, _, g, a in entries:
        if a not in index[id(g)]:
            continue
        if g is f:
            cases.setdefault(id(f), set()).add(index[id(f)][a])
            continue
        parts.setdefault(id(f), []).append((g, a))
        if a != g.addr:
            unknown.setdefault(id(g), set()).add(index[id(g)][a])
    for f in funcs:
        for insn in f.insns:
            call = insn.mnem.startswith("call")
            if call or is_jump(insn):
                g, a = goes_to(f, insn)
                if g is None or g is f and not call and branch_reloc(insn) is None:
                    continue                        # (dataflow() follows it)
                if g is not f:
                    reached.add(id(g))
                if a != g.addr and a in index[id(g)]:
                    unknown.setdefault(id(g), set()).add(index[id(g)][a])
    return cases, unknown, parts, reached


def read32(data, a, signed=False):
    if not all(a + k in data for k in range(4)):
        return None
    return int.from_bytes(bytes(data[a + k] for k in range(4)), "little", signed=signed)


def table_targets(f, i, ctx):
    """the addresses (offsets in f's section, for objects) of a proven jump
    table dispatch at f.insns[i], or None"""
    d = jump_table_dispatch(f, i, ctx.incoming_for(f))
    if d is None:
        return None
    lea, load, count, kind = d[:4]
    disp = imm(load.mem[0]) if load.mem[0] else 0
    if ctx.kind == "image":
        lea_to = lea.addr + lea.size + (imm(lea.mem[0]) if lea.mem[0] else 0)
        out = []
        for k in range(count):
            if kind == "rva":
                if not ctx.image_base or lea_to != ctx.image_base:
                    return None
                v = read32(ctx.data, ctx.image_base + disp + 4 * k)
                if v is None:
                    return None
                out.append(ctx.image_base + v)
            else:
                v = read32(ctx.data, lea_to + 4 * k, signed=True)
                if v is None:
                    return None
                out.append(lea_to + v)
        return out
    if ctx.kind == "coff-object":
        return coff_table(f, lea, load, count, kind, ctx.coff)
    if kind != "rel" or not lea.relocs:
        return None
    # ELF object: entries R_X86_64_PC32 against f's section, addend target + 4k
    off, rtype, sym, addend = lea.relocs[0]
    if rtype != "R_X86_64_PC32" or sym not in ctx.syms:
        return None
    sec, value = ctx.syms[sym]
    table = value + addend + (lea.addr + lea.size - off)
    entries = ctx.drel.get(sec, {})
    out = []
    for k in range(count):
        e = entries.get(table + 4 * k)
        if e is None or e[0] != "R_X86_64_PC32" or e[1] != f.section:
            return None
        out.append(e[2] - 4 * k)
    return out


def coff_table(f, lea, load, count, kind, coff, with_range=False):
    """jump table targets (offsets in f's section) of a COFF object: clang's
    'rel' tables (entries REL32 against f's section, relative to the table)
    and MSVC's 'rva' tables (lea __ImageBase; the load's displacement an
    ADDR32NB field naming the table; entries ADDR32NB). with_range: also
    (section, start, end) of the table. None when that cannot be shown."""
    import struct
    if coff is None or f.section_number is None:
        return None
    code, crel = coff.section(f.section_number)

    def field(insn, types):
        o = next((o for o in crel if insn.addr <= o < insn.addr + insn.size), None)
        if o is None or crel[o][0] not in types or o + 4 > insn.addr + insn.size:
            return None
        return o

    fl = field(lea, (4,))                                   # IMAGE_REL_AMD64_REL32
    if fl is None:
        return None
    lsym = crel[fl][1]
    if kind == "rva":
        if coff.symbol_info[lsym][0] != "__ImageBase" or struct.unpack_from("<i", code, fl)[0] != 0:
            return None
        fd = field(load, (3,))                              # IMAGE_REL_AMD64_ADDR32NB
        if fd is None:
            return None
        tsec, tval = coff.symbols[crel[fd][1]]
        table = tval + struct.unpack_from("<i", code, fd)[0]
        entry_type = 3
    else:
        tsec, tval = coff.symbols[lsym]
        table = tval + struct.unpack_from("<i", code, fl)[0] + (lea.addr + lea.size) - (fl + 4)
        entry_type = 4
    if tsec <= 0:
        return None
    tdata, trel = coff.section(tsec)
    targets = []
    for k in range(count):
        e = table + 4 * k
        if e not in trel or trel[e][0] != entry_type or e + 4 > len(tdata):
            return None
        esec, evalue = coff.symbols[trel[e][1]]
        if esec != f.section_number:
            return None
        v = struct.unpack_from("<i", tdata, e)[0]
        # rel: S + field - (P + 4) = target - table; rva: S + field
        targets.append(evalue + v - 4 - 4 * k if kind == "rel" else evalue + v)
    if with_range:
        return targets, (tsec, table, table + 4 * count)
    return targets


def indirect_exit(insn):
    """an indirect jump through a RIP-relative pointer (the import table, a
    GOT entry): it leaves the function"""
    return insn.ops.startswith("*") and "(%rip)" in insn.ops


def through_table(insn):
    """whether an indirect jump can be one through a jump table: through a
    register, or through memory that a register addresses, not through a
    pointer at a fixed place. (A limit: a retpoline with a jump table, which
    takes -mindirect-branch and -fjump-tables, is a direct jump to a thunk.)"""
    return insn.mem[1] != "%rip" if insn.mem else insn.ops.startswith("*%")


def prune_unreachable(funcs, ctx, redecode=None):
    """the instructions of a symbol-less image reachable from a function
    entry (MSVC's jump tables are data in the code), across functions, and
    decode findings. A branch into the span of a function that does not land
    on a decoded instruction (code after data inside the function, which
    shifted the linear decoding: MSVC debug builds put jump tables there) is
    decoded again from its target with redecode(start, stop), until that
    decoding meets an earlier one. Decodings are only ever added, never
    replaced, and reachability is computed again, with the jump-table proofs
    seeing the branches of everything decoded so far, until nothing new is
    decoded. Reachable instructions that overlap, and reachable bytes that
    are no instruction, are findings. An indirect jump that is not a proven
    table keeps all of its function. A limit: MSVC /Od jump tables, whose
    index is in a stack slot, are not proven (jump_table_dispatch()), so
    the bytes of such a table count as reachable code and fail the audit
    wherever they decode to a finding."""
    import bisect
    decoded = {id(f): {i.addr: i for i in f.insns} for f in funcs}
    spans = sorted((f.addr, f.span_end(), k) for k, f in enumerate(funcs))
    views = {}

    def func_at(a):
        for lo, hi, k in spans:
            if lo <= a < hi:
                return funcs[k]
        return None

    def refresh(f):
        f.insns = sorted(decoded[id(f)].values(), key=lambda i: i.addr)
        views[id(f)] = [i.addr for i in f.insns]

    def decode_at(f, a):
        """decode f from a until meeting an earlier decoding; True if a now starts an instruction"""
        if redecode is None:
            return False
        got = False
        for n in redecode(a, f.span_end()):
            if n.addr != a and n.addr in decoded[id(f)]:
                break                                   # back in step
            decoded[id(f)].setdefault(n.addr, n)
            got = got or n.addr == a
        refresh(f)
        return got

    for f in funcs:
        refresh(f)
    while True:
        # every branch of everything decoded so far can enter a dispatch
        ctx.incoming = incoming_targets(funcs, "image")
        grew = False
        reach = {id(f): set() for f in funcs}
        problems = {}
        work = [(f, f.addr) for f in funcs if f.insns]

        def go(f, a, insn):
            g = func_at(a)
            if g is not None:
                work.append((g, a))

        while work:
            f, a = work.pop()
            if a in reach[id(f)]:
                continue
            if a not in decoded[id(f)]:
                if not decode_at(f, a):
                    problems[(id(f), a)] = ("decode", f, f.insns[max(0, bisect.bisect_left(views[id(f)], a) - 1)],
                                            f"branch to {a:#x}, not the start of a decoded instruction")
                    continue
                grew = True
            reach[id(f)].add(a)
            insn = decoded[id(f)][a]
            k = bisect.bisect_left(views[id(f)], a)
            nxt = insn.addr + insn.size
            m = insn.mnem
            if insn.bad:
                problems[(id(f), a)] = ("decode", f, insn, "bytes that are no instruction")
                continue
            if m in RET or m in ("ud2", "hlt"):
                continue
            if is_jump(insn) and indirect(insn):
                if indirect_exit(insn):
                    continue
                t = table_targets(f, k, ctx) if insn.ops.startswith("*%") else None
                if t is None:
                    work.extend((f, i.addr) for i in f.insns)
                else:
                    for b in t:
                        go(f, b, insn)
                continue
            if (is_jump(insn) or m.startswith("call")) and insn.target is not None:
                go(f, insn.target, insn)
                if m in UNCOND:
                    continue
            go(f, nxt, insn)
        if not grew:
            break
    for f in funcs:
        kept = sorted((decoded[id(f)][a] for a in reach[id(f)]), key=lambda i: i.addr)
        for p, q in zip(kept, kept[1:]):
            if p.addr + p.size > q.addr:
                problems[(id(f), q.addr)] = ("decode", f, q,
                                             f"reachable instructions overlap ({p.addr:#x} and {q.addr:#x})")
        f.insns = kept
    return [f for f in funcs if f.insns], list(problems.values())


def decode_findings(funcs):
    """for objects and images with symbols (all decoded instructions are
    checked): bytes that are no instruction, and direct branches into a
    function's span that do not land on a decoded instruction"""
    starts, spans = {}, {}
    for f in funcs:
        k = (f.unit, f.section, f.section_number)
        starts.setdefault(k, set()).update(insn.addr for insn in f.insns)
        spans.setdefault(k, []).append((f.addr, f.span_end()))
    out = []
    for f in funcs:
        k = (f.unit, f.section, f.section_number)
        for insn in f.insns:
            if insn.bad:
                out.append(("decode", f, insn, "bytes that are no instruction"))
            elif (is_jump(insn) or insn.mnem.startswith("call")) and insn.target is not None \
                    and branch_reloc(insn) is None and insn.target not in starts[k] \
                    and any(lo <= insn.target < hi for lo, hi in spans[k]):
                out.append(("decode", f, insn,
                            f"branch to {insn.target:#x}, not the start of a decoded instruction"))
    return out


ARCHIVE_MAGIC = b"!<arch>\n"
IL_MAGIC = bytes.fromhex("38feb30ca5d9ab4dac9bd6b6222653c2")       # MSVC /GL (LLVM's ClGlObjMagic)
BIGOBJ_MAGIC = bytes.fromhex("c7a1bad1eebaa94baf20faf66aa4dcb8")


# The records the library and its objects carry: a prefix, then a value up
# to a NUL. A candidate whose printable text after the prefix is not ended
# by a NUL (as in compressed data) is no record; any other value that is
# not one of its kind's is malformed, and fails the audit.
ISA_PREFIX = b"pffft-isa-x86-64:"
W8_PREFIX = b"pffft-w8-object:"
V3_PREFIX = b"pffft-v3-copy:"
ISA_RECORD = re.compile(r"(baseline|above-baseline),fma=(on|off)")
W8_RECORDS = ("disabled", "fma=on", "fma=off")
V3_RECORDS = ("built", "used")


def record_values(path, prefix):
    """the values of the records with the prefix in a file's bytes"""
    with open(path, "rb") as fh:
        data = fh.read()
    return [m.group(1).decode() for m in re.finditer(re.escape(prefix) + rb"([\x20-\x7e]*)\0", data)]


def isa_records(files):
    """the ISA records in the files' bytes, (class, fma), of the valid ones
    (records_problem() rejects the others)"""
    found = set()
    for path in files:
        for value in record_values(path, ISA_PREFIX):
            m = ISA_RECORD.fullmatch(value)
            if m:
                found.add((m.group(1), m.group(2)))
    return found


def isa_markers(files):
    """the ISA classes of the records in the files' bytes"""
    return {cls for cls, _ in isa_records(files)}


def records_problem(objdump, files, wide_objects, v3_objects, ltcg_objects=()):
    """a message for records that cannot be trusted, else None: a malformed
    record of any kind, in any file given (an object named by --wide-object,
    --v3-object or --ltcg-objects too, which never stands in for the files'
    ISA record);
    ISA records without their fma part (incomplete) or in disagreement; an
    8-lane object (--wide-object) with more than one record of its own, or
    with code but no FMA record, or one that disagrees with the library's,
    or without code but with an FMA record (it may hold "disabled" only)"""
    isa = set()
    supplied = list(dict.fromkeys(files + wide_objects + v3_objects + list(ltcg_objects)))
    for path in supplied:
        for value in record_values(path, ISA_PREFIX):
            if ISA_RECORD.fullmatch(value):
                isa.add(value)
            elif value in ("baseline", "above-baseline"):
                return (f"{path}: an ISA record without its fma part (pffft-isa-x86-64:{value}): incomplete, "
                        "a library older than this audit")
            else:
                return f"{path}: a malformed ISA record: pffft-isa-x86-64:{value}"
    if len(isa) > 1:
        return "conflicting ISA records: " + ", ".join(sorted(isa))
    for path in supplied:
        for prefix, valid in ((W8_PREFIX, W8_RECORDS), (V3_PREFIX, V3_RECORDS)):
            for value in record_values(path, prefix):
                if value not in valid:
                    return f"{path}: a malformed record: {prefix.decode()}{value}"
    for path in wide_objects:
        values = set(record_values(path, W8_PREFIX))
        if len(values) > 1:
            return f"{path}: conflicting records of the 8-lane object: " + ", ".join(sorted(values))
        code = has_code(objdump, path)
        if code and not values & {"fma=on", "fma=off"}:
            return f"{path}: the 8-lane object holds no FMA record (pffft-w8-object:fma=on|off)"
        if not code and values & {"fma=on", "fma=off"}:
            return f"{path}: an 8-lane object without code holds an FMA record (it may hold pffft-w8-object:disabled only)"
    return fma_permission(files, wide_objects, objdump)[1]


def fma_permission(files, wide_objects, objdump):
    """(whether FMA is allowed in the 8-lane backend, or None, and a message
    where the library's ISA record and the 8-lane object's disagree), of
    records records_problem() accepted"""
    fmas = {f for _, f in isa_records(files)}
    for path in wide_objects:
        if has_code(objdump, path):
            fmas |= {v.split("=")[1] for v in record_values(path, W8_PREFIX)}
    if len(fmas) > 1:
        return None, "conflicting FMA records: " + ", ".join(sorted(fmas))
    return fmas != {"off"}, None


# pffft.c uses the 4-lane FMA copy (MSVC builds, PFFFT_V3); the copy's
# object compiled it (src/pffft_v3_tu.c, PFFFT_V3_BUILT)
V3_USED_MARKER = b"pffft-v3-copy:used\0"
V3_BUILT_MARKER = b"pffft-v3-copy:built\0"


def holds(files, marker):
    """whether one of the files holds the marker"""
    for path in files:
        with open(path, "rb") as fh:
            if marker in fh.read():
                return True
    return False


def section_headers(objdump, path):
    """(name, size, flags) of an object's sections (objdump -h)"""
    out = subprocess.run([objdump, "-h", "-w", path], check=True, stdout=subprocess.PIPE, text=True).stdout
    # index, name, size, VMA, LMA, file offset, alignment, flags
    return [(m.group(1), int(m.group(2), 16), m.group(3)) for m in re.finditer(
        r"^ *\d+ (.*?) +([0-9a-f]{8,})(?: +[0-9a-f]{8,}){3} +2\*\*\d+ *(.*)$", out, re.M)]


def has_code(objdump, path):
    """whether the object has a section of code with bytes"""
    return any(size > 0 and "CODE" in flags for _, size, flags in section_headers(objdump, path))


def holds_lto(objdump, path):
    """whether the object holds its code for link-time optimization, from
    which the linker generates the program's: LLVM bitcode, or a section of
    GCC's (.gnu.lto_*) or LLVM's (.llvm.lto), with machine code beside it
    (fat objects) or without"""
    return object_kind(path) == "bitcode" or any(
        name.startswith(".gnu.lto_") or name == ".llvm.lto" for name, _, _ in section_headers(objdump, path))


def v3_object_without_copy(objdump, path):
    """the 4-lane FMA object of a build without the copy: no marker of it,
    and no machine code (data only)"""
    return not holds([path], V3_BUILT_MARKER) and not has_code(objdump, path)


def wide_object_disabled(objdump, path):
    """MSVC's 8-lane object of a build without the backend: its marker of
    that, and no machine code (data only); any other object, an empty one
    without the marker too, is not"""
    return set(record_values(path, W8_PREFIX)) == {"disabled"} and not has_code(objdump, path)


def archive_members(path):
    """(the members of an archive, in their order, as (name, contents, their
    bytes in the archive), and its table of long names, as in the archive)"""
    with open(path, "rb") as fh:
        data = fh.read()
    if data[:8] != ARCHIVE_MAGIC:
        raise SystemExit(f"{path}: a thin archive, which does not hold its members: not supported")
    members, table, long_names, at = [], b"", b"", 8
    while at < len(data):
        header = data[at:at + 60]
        if len(header) != 60 or header[58:] != b"`\n":
            raise SystemExit(f"{path}: an archive this audit cannot read")
        name, size = header[:16].rstrip(b" "), int(header[48:58])
        contents, end = data[at + 60:at + 60 + size], at + 60 + size + size % 2
        raw, at = data[at:end], end
        long_name = re.match(rb"/(\d+)", name)
        if name[:1] == b"/" and not long_name:         # the table of long names, or one of symbols
            if name == b"//":
                table, long_names = raw, contents
            continue
        if long_name:
            # ended by "/\n", or by a NUL (llvm-ar for COFF)
            name = re.match(rb"[^\n\0]*", long_names[int(long_name.group(1)):]).group()
        elif name[:3] == b"#1/":                       # BSD: the name before the contents
            size = int(name[3:])
            name, contents = contents[:size].rstrip(b"\0"), contents[size:]
        if name not in (b"__.SYMDEF", b"__.SYMDEF SORTED", b"__.SYMDEF_64", b"__.SYMDEF_64 SORTED"):    # (BSD's symbols)
            members.append((os.fsdecode(name[:-1] if name[-1:] == b"/" else name), contents, raw))
    return members, table


def lto_inputs(objdump, files, image, tmp):
    """what is audited of a library (files: its archive) that an image is
    linked with, where a member holds its code for link-time optimization,
    from which the linker generates the image's: (the files, those of them
    that each stand for the whole library), else None. The image is audited,
    and the archive: as it is, where each of those members holds machine code
    too, else a copy without those that do not, if any code is left in it
    (objdump cannot read an archive with LLVM bitcode)"""
    lto, rest = [], []
    for path in files:
        members, table = archive_members(path) if object_kind(path) == "archive" else ([(path, None, None)], b"")
        kept = []
        for name, contents, raw in members:
            member = path
            if raw is not None:
                member = os.path.join(tmp, "member")
                with open(member, "wb") as fh:
                    fh.write(contents)
            coded = object_kind(member) != "bitcode" and has_code(objdump, member)
            if holds_lto(objdump, member):
                lto.append(os.path.basename(name))
                if not coded:
                    continue
            kept.append((raw, coded))
        if len(kept) == len(members):
            rest.append(path)
        elif any(coded for _, coded in kept):
            rest.append(os.path.join(tmp, f"{len(rest)}-{os.path.basename(path)}"))
            with open(rest[-1], "wb") as fh:
                fh.write(ARCHIVE_MAGIC + table + b"".join(raw for raw, _ in kept))
    if not lto:
        return None
    print(f"link-time optimization ({', '.join(lto)}): auditing {os.path.basename(image)} as well")
    return rest + [image], [p for p in rest if p in files] + [image]


def library_objects(library):
    """the Lib:Object selection of --map-library: the members of the library
    of that name (its file name without the extension, as the map writes
    it, case ignored) and objects outside a library, not the linker's own
    entries ("<linker-defined>") or other libraries' members"""
    prefix = library.lower() + ":"

    def selected(obj):
        o = obj.lower()
        if o.startswith(prefix):
            o = o[len(prefix):]
        return o != "" and ":" not in o and "<" not in o
    return selected


def marker_status(markers, without_code, required=False):
    """77 to skip the audit (built above baseline), 1 to fail (no marker,
    or both, or above baseline where the audit is required), None to
    audit; without_code: a file holds no machine code"""
    if markers == {"above-baseline"} and required:
        print("the library's ISA marker says its baseline code was compiled for more than baseline "
              "x86-64, but this build must be audited (PFFFT_REQUIRE_ISA_AUDIT=1)")
        return 1
    if markers == {"above-baseline"}:
        print("the library's ISA marker says its baseline code was compiled for more than baseline "
              "x86-64 (the build's flags name a later instruction set): audit skipped")
        return 77
    if len(markers) > 1:
        print("conflicting ISA markers: " + ", ".join(sorted(markers)))
        return 1
    if not markers:
        if without_code:
            print("no ISA marker in these files (an object without machine code): the linked image's audit checks it")
            return None
        print("no ISA marker (pffft-isa-x86-64:...) in these files: not the library, or built without it")
        return 1
    return None


def object_kind(path):
    """'il' (MSVC /GL), 'bitcode' (LLVM, also wrapped), 'bigobj', 'archive' or
    'other' from a file's header"""
    with open(path, "rb") as fh:
        head = fh.read(32)
    if head[:4] == b"\x00\x00\xff\xff" and len(head) >= 28:
        if head[12:28] == IL_MAGIC:
            return "il"
        if head[12:28] == BIGOBJ_MAGIC:
            return "bigobj"
    if head[:4] in (b"BC\xc0\xde", b"\xde\xc0\x17\x0b"):
        return "bitcode"
    return "archive" if head[:8] in (ARCHIVE_MAGIC, b"!<thin>\n") else "other"


def tables(objdump, path):
    """{unit: {symbol: (section, value)}}, {unit: {section: alignment}} (and
    "shared names" if an allocated section has another's name), {unit: set of
    local (static) symbols}, {(unit, section, value): [names]} of the ELF
    function symbols, and the first with all symbols: it lacks those of ELF
    sections whose names start without a dot"""
    syms, secs, local, fsyms, every, unit, seen = {}, {}, {}, {}, {}, (path, 1), {}
    for line in run(objdump, "-t", "-w", path).splitlines():
        name = file_header(line)
        if name is not None:
            unit = unit_key(seen, name); continue
        p = line.split()
        # ELF: value flags... section size name
        if len(p) >= 4 and re.fullmatch(r"[0-9a-f]{8,16}", p[0]):
            sec = next((x for x in p[1:-1] if x.startswith((".", "*")) and x != "*ABS*"), None)
            if sec:
                syms.setdefault(unit, {})[p[-1]] = (sec, int(p[0], 16))
                if "F" in p[1:-3]:
                    fsyms.setdefault((unit, sec, int(p[0], 16)), []).append(p[-1])
            if p[1] == "l":
                local.setdefault(unit, set()).add(p[-1])
            # (seven columns of flags, the section, a tab)
            m = re.match(r"^[0-9a-f]+ .{7} (\S+)\t", line)
            if m:
                every.setdefault(unit, {})[p[-1]] = (m.group(1), int(p[0], 16))
            continue
        # COFF: [ n](sec  k)(fl ..)(ty ..)(scl ..) (nx ..) 0xvalue name
        m = re.match(r"^\[\s*\d+\]\(sec\s+(-?\d+)\).*\(scl\s+(\d+)\).*\s0x([0-9a-f]+)\s+(\S+)$", line)
        if m:
            syms.setdefault(unit, {})[m.group(4)] = (int(m.group(1)), int(m.group(3), 16))
            every.setdefault(unit, {})[m.group(4)] = syms[unit][m.group(4)]
            if m.group(2) in ("3", "6"):            # IMAGE_SYM_CLASS_STATIC, _LABEL
                local.setdefault(unit, set()).add(m.group(4))
    unit, seen = (path, 1), {}
    for line in run(objdump, "-h", "-w", path).splitlines():
        name = file_header(line)
        if name is not None:
            unit = unit_key(seen, name); continue
        m = re.match(r"^\s*(\d+)\s+(\S+)\s+[0-9a-f]+\s+([0-9a-f]+)\s+[0-9a-f]+\s+[0-9a-f]+\s+2\*\*(\d+)", line)
        if m:
            d = secs.setdefault(unit, {})
            allocated = "ALLOC" in line or d.get(("allocated", m.group(2)), False)
            if m.group(2) in d and allocated:
                d["shared names"] = True
            d["allocated", m.group(2)] = allocated
            d[m.group(2)] = (1 << int(m.group(4)))
            d[int(m.group(1)) + 1] = (1 << int(m.group(4)))     # COFF section numbers
            d[("name", int(m.group(1)) + 1)] = m.group(2)
            d[("vma", m.group(2))] = int(m.group(3), 16)
    return syms, secs, local, fsyms, every


def data_relocations(objdump, path):
    """{unit: {section: {offset: (type, symbol, addend)}}} of all sections"""
    out, unit, section, seen = {}, (path, 1), "", {}
    for line in run(objdump, "-r", "-w", path).splitlines():
        name = file_header(line)
        if name is not None:
            unit = unit_key(seen, name); continue
        m = re.match(r"^RELOCATION RECORDS FOR \[(.+)\]:", line)
        if m:
            section = m.group(1); continue
        m = re.match(r"^([0-9a-f]+)\s+(\S+)\s+(\S+)$", line)
        if m:
            sym, addend = split_symbol(m.group(3))
            out.setdefault(unit, {}).setdefault(section, {})[int(m.group(1), 16)] = (m.group(2), sym, addend)
    return out


class Coff:
    """sections, relocations and symbols of a plain COFF object (x86-64),
    read directly: MSVC names all its COMDAT code sections .text$mn, and
    GNU objdump then puts one section's symbols into the others too"""
    def __init__(self, path):
        import struct
        data = open(path, "rb").read()
        machine, nsec, _, symptr, nsym, opt, _ = struct.unpack_from("<HHIIIHH", data, 0)
        if machine != 0x8664:
            raise ValueError("not an x86-64 COFF object")
        strtab = symptr + 18 * nsym

        def name(raw):
            if raw[:4] == b"\0\0\0\0":
                off = struct.unpack_from("<I", raw, 4)[0]
                return data[strtab + off:data.index(b"\0", strtab + off)].decode(errors="replace")
            return raw.rstrip(b"\0").decode(errors="replace")

        self.sections = []          # 1-based: (raw bytes, {offset: (type, symbol index)})
        self.section_info = []      # 1-based: (name, characteristics)
        for k in range(nsec):
            h = 20 + opt + 40 * k
            sname, _, _, size, raw, relptr, _, nrel, _, chars = struct.unpack_from("<8sIIIIIIHHI", data, h)
            relocs = {}
            for r in range(nrel):
                va, si, typ = struct.unpack_from("<IIH", data, relptr + 10 * r)
                relocs[va] = (typ, si)
            if sname.startswith(b"/"):
                sname_s = name(b"\0\0\0\0" + struct.pack("<I", int(sname[1:].rstrip(b"\0") or 0)))
            else:
                sname_s = sname.rstrip(b"\0").decode(errors="replace")
            self.sections.append((data[raw:raw + size] if chars & 0x80 == 0 else b"", relocs))
            self.section_info.append((sname_s, chars))
        self.symbols = {}           # index: (section number, value)
        self.symbol_info = {}       # index: (name, storage class, type)
        k = 0
        while k < nsym:
            e = symptr + 18 * k
            value, secnum, typ, scl, naux = struct.unpack_from("<IhHBB", data, e + 8)
            self.symbols[k] = (secnum, value)
            self.symbol_info[k] = (name(data[e:e + 8]), scl, typ)
            k += 1 + naux

    def section(self, number):
        return self.sections[number - 1]

    def alignment(self, number):
        v = (self.section_info[number - 1][1] >> 20) & 0xF
        return 1 << (v - 1) if v else 16


COFF_REL = {1: "IMAGE_REL_AMD64_ADDR64", 2: "IMAGE_REL_AMD64_ADDR32", 3: "IMAGE_REL_AMD64_ADDR32NB",
            4: "IMAGE_REL_AMD64_REL32", 5: "IMAGE_REL_AMD64_REL32_1", 6: "IMAGE_REL_AMD64_REL32_2",
            7: "IMAGE_REL_AMD64_REL32_3", 8: "IMAGE_REL_AMD64_REL32_4", 9: "IMAGE_REL_AMD64_REL32_5"}


def disassemble_raw(objdump, code, ranges):
    """[Insn] of the byte ranges [(start, end)] of a code section, decoded
    without symbols (objdump -b binary), at their section offsets"""
    out = []
    with tempfile.TemporaryDirectory() as tmp:
        for start, end in ranges:
            if end <= start:
                continue
            bin_path = os.path.join(tmp, "s.bin")
            with open(bin_path, "wb") as fh:
                fh.write(code[start:end])
            text = run(objdump, "-D", "-b", "binary", "-m", "i386:x86-64", "-w",
                       f"--adjust-vma={start:#x}", bin_path)
            for line in text.splitlines():
                m = INSN.match(line)
                if not m:
                    continue
                insn_text = m.group(3)
                code_bytes = [int(b, 16) for b in m.group(2).split()]
                if not insn_text.strip() and out:
                    prev = out[-1]
                    prev.code += code_bytes; prev.size = len(prev.code)
                    continue
                out.append(Insn(int(m.group(1), 16), code_bytes, insn_text))
    return out


def decode_coff_section(objdump, coff, n, unit, key, syms):
    """the functions of code section n, each decoded from its own start up
    to the next; the bytes of jump tables the dispatch code proves to be in
    the section (MSVC's) are data, everything else is decoded (an address
    relocation inside an instruction stays part of it)"""
    code, relocs = coff.section(n)
    sname = coff.section_info[n - 1][0]
    by_offset = {}
    for k, (sn, v) in coff.symbols.items():
        if sn == n and coff.symbol_info[k][2] == 0x20:
            by_offset.setdefault(v, set()).add(coff.symbol_info[k][0])
    if not by_offset:
        # hand-written assembly: its labels are untyped symbols (compilers
        # mark functions with type 0x20 and also emit untyped $LN labels)
        for k, (sn, v) in coff.symbols.items():
            nm, scl, _ = coff.symbol_info[k]
            if sn == n and scl in (2, 3, 6) and nm != sname and not nm.startswith((".", "$")):
                by_offset.setdefault(v, set()).add(nm)
    if not by_offset:
        by_offset = {0: {f"{sname}#{n}"}}               # code without a function symbol
    starts = sorted(by_offset)
    data = set()                                        # (start, end) of proven tables
    for _ in range(16):
        cuts = sorted(set(starts) | {a for r in data for a in r} | {len(code)})
        ranges = [(lo, hi) for lo, hi in zip(cuts, cuts[1:])
                  if not any(d0 <= lo < d1 for d0, d1 in data)]
        insns = disassemble_raw(objdump, code, ranges)
        for insn in insns:
            for off in range(insn.addr, insn.addr + insn.size):
                if off in relocs:
                    typ, si = relocs[off]
                    insn.relocs.append((off, COFF_REL.get(typ, f"IMAGE_REL_AMD64_{typ}"), key(si), 0))
        funcs = []
        for j, addr in enumerate(starts):
            end = starts[j + 1] if j + 1 < len(starts) else len(code)
            names = sorted(by_offset[addr])
            f = Function(unit, sname, names[0], addr, names)
            f.section_number, f.end = n, end
            f.insns = [i for i in insns if addr <= i.addr < end and not any(d0 <= i.addr < d1 for d0, d1 in data)]
            funcs.append(f)
        found = set()
        incoming = incoming_targets(funcs, "coff-object", {unit: syms}).get((unit, n), set())
        for f in funcs:
            for i, insn in enumerate(f.insns):
                if is_jump(insn) and insn.ops.startswith("*%"):
                    d = jump_table_dispatch(f, i, incoming)
                    if d is None:
                        continue
                    r = coff_table(f, d[0], d[1], d[2], d[3], coff, with_range=True)
                    if r is not None and r[1][0] == n:
                        found.add(r[1][1:])
        if found <= data:
            return funcs
        data |= found
    return funcs


def parse_coff(objdump, path):
    """functions, symbol and section tables, static names and the
    unreferenced static functions of a COFF object, from its own tables"""
    coff = Coff(path)
    unit = (path, 1)
    funcs, syms, secs, local = [], {}, {}, set()
    def key(si):
        """section symbols (named like their, often duplicated, sections)
        by name@section, all others by name"""
        nm = coff.symbol_info.get(si, ("?", 0, 0))[0]
        sn = coff.symbols.get(si, (0, 0))[0]
        if sn > 0 and nm == coff.section_info[sn - 1][0]:
            return f"{nm}@{sn}"
        return nm

    for k, (secnum, value) in coff.symbols.items():
        if secnum > 0:
            syms[key(k)] = (secnum, value)
        nm, scl, typ = coff.symbol_info[k]
        if scl in (3, 6):
            local.add(nm)
    for n in range(1, len(coff.sections) + 1):
        secs[n] = coff.alignment(n)
    referenced, whole = set(), set()
    for n, (code, relocs) in enumerate(coff.sections, 1):
        sname, chars = coff.section_info[n - 1]
        unwind = sname.startswith(UNWIND_DEBUG_SECTIONS)
        for off, (typ, si) in relocs.items():
            nm, scl, styp = coff.symbol_info.get(si, ("", 0, 0))
            if not unwind:
                referenced.add(nm)
                if styp != 0x20 and coff.symbols.get(si, (0, 0))[0] > 0 \
                        and coff.section_info[coff.symbols[si][0] - 1][1] & 0x20:
                    whole.add(coff.symbols[si][0])     # a code section symbol: not resolved
        if not chars & 0x20 or not code:
            continue
        funcs += decode_coff_section(objdump, coff, n, unit, key, syms)
    # direct branches the assembler resolved (no relocation) refer too
    starts = {(f.section_number, f.addr): f for f in funcs}
    for f in funcs:
        for insn in f.insns:
            if insn.target is not None and not insn.relocs:
                t = starts.get((f.section_number, insn.target))
                if t is not None and t is not f:
                    referenced.update(t.aliases)
                    insn.target_name = insn.target_name or t.name
    dead = {(unit, f.name) for f in funcs
            if all(a in local and a not in referenced for a in f.aliases) and f.section_number not in whole}
    return coff, funcs, {unit: syms}, {unit: secs}, dead


UNWIND_DEBUG_SECTIONS = (".pdata", ".xdata", ".eh_frame", ".debug", ".gcc_except_table", ".sframe")


def unreferenced(objdump, path, funcs, local):
    """(unit, name) of the static functions of relocatable objects that no
    relocation and no direct branch refers to: copies a compiler emitted but
    nothing calls (MSVC keeps some of its inline functions so). A relocation
    against a code section symbol, whose target this does not resolve, keeps
    every function of that section."""
    refs, unit, whole, section, seen = set(), (path, 1), set(), "", {}
    for line in run(objdump, "-r", "-w", path).splitlines():
        name = file_header(line)
        if name is not None:
            unit = unit_key(seen, name); continue
        m = re.match(r"^RELOCATION RECORDS FOR \[(.+)\]:", line)
        if m:
            section = m.group(1); continue
        if section.startswith(UNWIND_DEBUG_SECTIONS):
            continue          # unwind and debug data name every function
        m = re.match(r"^[0-9a-f]+\s+\S+\s+(\S+)$", line)
        if m:
            sym, _ = split_symbol(m.group(1))
            refs.add((unit, sym))
            if sym.startswith(".text"):
                whole.add((unit, sym))
    for f in funcs:
        for insn in f.insns:
            if insn.target_name:
                refs.add((f.unit, insn.target_name))
    dead = set()
    for f in funcs:
        if all(a in local.get(f.unit, set()) and (f.unit, a) not in refs for a in f.aliases) \
                and (f.unit, f.section) not in whole:
            dead.add((f.unit, f.name))
    return dead


# ---------------------------------------------------------------------------
# control flow

RET = {"ret", "retq", "retl", "retn"}
UNCOND = {"jmp", "jmpq", "ljmp"}


def is_jump(insn):
    """jumps, also the conditional loop family (loop, loope, loopne)"""
    return insn.mnem.startswith(("j", "loop"))


def branch_reloc(insn):
    """the symbol a branch's relocated displacement refers to: such a branch
    leaves the function (the assembler resolves branches within it), even
    where the unrelocated displacement points inside it"""
    if not (is_jump(insn) or insn.mnem.startswith("call")):
        return None
    for off, rtype, sym, addend in insn.relocs:
        if insn.addr < off < insn.addr + insn.size:
            return sym
    return None


def indirect(insn):
    return insn.target is None and insn.ops.startswith("*")


def successors(func, i, addr_index, blocks):
    insn = func.insns[i]
    m = insn.mnem
    nxt = [i + 1] if i + 1 < len(func.insns) else []
    if m in RET or m in ("ud2", "hlt"):
        return []
    if is_jump(insn):
        if branch_reloc(insn) is not None:
            return [] if m in UNCOND else nxt         # tail jump to another symbol
        if insn.target is not None:
            idx = addr_index.get(insn.target)
            if idx is None:
                return [] if m in UNCOND else nxt     # leaves the function: tail jump
            return [idx] if m in UNCOND else [idx] + nxt
        # indirect jump (a jump table): to any block start
        return blocks
    return nxt


def index_by_addr(func):
    return {insn.addr: i for i, insn in enumerate(func.insns)}


def block_starts(func, addr_index):
    """direct jump targets and instructions after a jump or return; the
    targets of jump tables are among them (they are not reached by falling
    through from the code before them)"""
    starts = set()
    for i, insn in enumerate(func.insns):
        if is_jump(insn) and insn.target in addr_index:
            starts.add(addr_index[insn.target])
        if (is_jump(insn) or insn.mnem in RET or insn.mnem == "ud2") and i + 1 < len(func.insns):
            starts.add(i + 1)
    return sorted(starts) or list(range(len(func.insns)))


def dataflow(func, entry, transfer, join, start=0, cases=None, unknown=()):
    """forward data flow over the instructions from one of them on; returns
    the state before each. cases: the instructions that jump tables name; if
    given, every jump that can be one through a table leads to them and to
    the block starts, also a jump through memory. unknown: instructions that
    are entered with nothing known, the empty state. A state None from
    transfer leads nowhere."""
    addr_index = index_by_addr(func)
    blocks = sorted({*block_starts(func, addr_index), *(cases or ())})
    before = [None] * len(func.insns)
    if not func.insns:
        return before
    before[start] = entry
    for i in unknown:
        before[i] = {}
    work = [start, *unknown]
    while work:
        i = work.pop()
        insn = func.insns[i]
        out = transfer(insn, before[i])
        if out is None:
            continue
        table = cases is not None and is_jump(insn) and indirect(insn) and through_table(insn)
        for s in blocks if table else successors(func, i, addr_index, blocks):
            new = out if before[s] is None else join(before[s], out)
            if new != before[s]:
                before[s] = new
                work.append(s)
    return before


# ---------------------------------------------------------------------------
# alignment

TOP = None
CALLER_SAVED = {"rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11"}


def reg(name):
    return GPR_ALIAS.get(name.lstrip("%"))


def imm(text):
    v = int(text, 16) if text.lower().startswith(("0x", "-0x")) else int(text)
    return v


def stack_transfer(insn, state, final=False):
    """the tracked registers behind an instruction, {register: its values
    modulo 32, or TOP}. final: of a linked program, whose instructions hold
    their values, also where it keeps the relocations"""
    st = dict(state)
    m, ops = insn.mnem, [o.strip() for o in split_operands(insn.ops)]

    def shift(r, d):
        if st.get(r) is not TOP and r in st:
            st[r] = frozenset((x + d) % 32 for x in st[r])

    if (PUSH.match(m) or POP.match(m) or m.startswith("leave")) and operand_16bit(insn):
        # pushw/popw/leavew (and their 0x66-prefixed forms) move rsp by 2:
        # what they write is not tracked (all of it, if that is not known)
        w = written(insn)
        if w is None:
            return {r: TOP for r in st}
        for r in w | {"rsp"}:
            st[r] = TOP
        return st
    if PUSH.match(m):
        shift("rsp", -8); return st
    if POP.match(m):
        shift("rsp", 8)
        if ops and reg(ops[0]):
            st[reg(ops[0])] = TOP
        return st
    if m.startswith("leave"):
        st["rsp"] = frozenset((x + 8) % 32 for x in st["rbp"]) if st.get("rbp") else TOP
        st["rbp"] = TOP
        return st
    if m.startswith("call"):
        for r in CALLER_SAVED:
            st[r] = TOP
        return st
    if len(ops) == 2 and reg(ops[1]):
        dst = reg(ops[1])
        if insn.relocs and not final and m in ("sub", "subq", "add", "addq", "and", "andq", "lea", "leaq"):
            st[dst] = TOP; return st          # by a value that the object does not hold
        if m in ("sub", "subq", "add", "addq") and ops[0].startswith("$"):
            d = imm(ops[0][1:])
            shift(dst, -d if m.startswith("sub") else d); return st
        if m in ("and", "andq") and ops[0].startswith("$") and ops[1].startswith("%r"):
            # e.g. and $-32: the low bits of the mask keep what is known
            low = imm(ops[0][1:]) & 31
            known = st[dst] if st.get(dst, TOP) is not TOP else range(32)
            st[dst] = frozenset(x & low for x in known)
            return st
        if m in ("mov", "movq") and ops[0].startswith("%r") and reg(ops[0]) and ops[1].startswith("%r"):
            st[dst] = st.get(reg(ops[0]), TOP); return st
        if m in ("lea", "leaq") and ops[1].startswith("%r"):
            mm = MEM.fullmatch(ops[0])
            if mm and mm.group(2) and not mm.group(3) and reg(mm.group(2)) in st \
                    and st[reg(mm.group(2))] is not TOP:
                d = imm(mm.group(1)) if mm.group(1) else 0
                st[dst] = frozenset((x + d) % 32 for x in st[reg(mm.group(2))]); return st
            st[dst] = TOP; return st
    # any other write to a tracked register forgets it; unknown effects
    # forget everything
    w = written(insn)
    if w is None:
        return {r: TOP for r in st}
    for r in w:
        st[r] = TOP
    return st


def operand_16bit(insn):
    """a 16-bit operand-size form: the 0x66 prefix, a w suffix, a 16-bit register"""
    k = 0
    while k < len(insn.code) and insn.code[k] in LEGACY_PREFIXES:
        if insn.code[k] == 0x66:
            return True
        k += 1
    if re.match(r"^(push|pop)f?w$", insn.mnem):
        return True
    return any(re.fullmatch(r"%([abcd]x|[sd]i|[bs]p|r\d+w)", o) for o in split_operands(insn.ops))


def stack_join(a, b):
    out = {}
    for r in set(a) | set(b):
        x, y = a.get(r, TOP), b.get(r, TOP)
        out[r] = TOP if x is TOP or y is TOP else x | y
    return out


def split_operands(ops):
    out, depth, cur = [], 0, ""
    for c in ops.split("#")[0]:
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
        if c == "," and depth == 0:
            out.append(cur); cur = ""
        else:
            cur += c
    if cur.strip():
        out.append(cur)
    return [o.strip() for o in out]


def rip_target(insn, syms, secs, linked):
    """(alignment of the section, offset in it) of a RIP-relative operand, or None"""
    disp = imm(insn.mem[0]) if insn.mem[0] else 0
    nxt = insn.addr + insn.size
    if linked:
        return 1 << 12, nxt + disp
    for off, rtype, sym, addend in insn.relocs:
        if not insn.addr <= off < nxt:
            continue
        if sym not in syms:
            return None
        sec, value = syms[sym]
        align = secs.get(sec)
        if align is None:
            return None
        if rtype.startswith("IMAGE_REL_AMD64_REL32"):
            k = int(rtype[-1]) if rtype[-2] == "_" else 0
            # the field holds the addend; the linker adds S - (P + 4 + k)
            return align, value + disp + addend + nxt - (off + 4 + k)
        if rtype in ("R_X86_64_PC32", "R_X86_64_PLT32", "R_X86_64_GOTPCREL"):
            # S + A - P, relative to the end of the instruction
            return align, value + addend + nxt - off
        return None
    return None


# ---------------------------------------------------------------------------
# checks

def check_file(objdump, path, allowed_wide, check_transitions=True, map_file=None, map_objects="."):
    """(functions with instructions, findings, names of those functions)"""
    formats, flags = objdump_header(objdump, path)
    if any("bigobj" in f for f in formats) or object_kind(path) == "bigobj":
        raise SystemExit(f"{path}: /bigobj COFF objects are not supported")
    linked = "EXEC_P" in flags or "DYNAMIC" in flags
    # a single COFF object (also one without relocations), not an archive
    coff_object = not linked and len(formats) == 1 and formats[0] in ("pe-x86-64", "coff-x86-64") \
        and object_kind(path) != "archive"
    findings = []
    if coff_object:
        coff, funcs, syms, secs, dead = parse_coff(objdump, path)
        every = syms
        ctx = Context("coff-object", coff=coff)
        ctx.incoming = incoming_targets(funcs, ctx.kind, syms)
        findings += decode_findings(funcs)
    elif map_file:
        mapped, image_base = msvc_map(map_file, map_objects)
        funcs = decode_mapped(objdump, path, mapped)
        # direct calls name what they call, also outside the audited objects
        # (the runtime helpers of NO_SSE_HELPERS)
        names_at = {a: names[0] for a, names, _ in mapped}
        for f in funcs:
            for insn in f.insns:
                if insn.target is not None and insn.target_name is None:
                    insn.target_name = names_at.get(insn.target)
        syms, secs, _, _, every = tables(objdump, path)
        ctx = Context("image", data=image_bytes(objdump, path, (".text", ".rdata", ".rodata")),
                      image_base=image_base)
        ctx.incoming = incoming_targets(funcs, ctx.kind)
        names_at_all = {a: names[0] for a, names, _ in mapped}

        def redecode(start, stop):
            out = decode_range(objdump, path, start, stop)
            for insn in out:
                if insn.target is not None and insn.target_name is None:
                    insn.target_name = names_at_all.get(insn.target)
            return out
        funcs, problems = prune_unreachable(funcs, ctx, redecode)
        findings += problems
        dead = set()
    else:
        funcs = parse(objdump, path)
        syms, secs, local, fsyms, every = tables(objdump, path)
        for k, f in enumerate(funcs):
            names = fsyms.get((f.unit, f.section, f.addr), [])
            if set(names) - {f.name}:
                g = Function(f.unit, f.section, f.name, f.addr, names)
                g.insns, g.end = f.insns, f.end
                funcs[k] = g
        if linked:
            ctx = Context("image", data=image_bytes(objdump, path, (".text", ".rdata", ".rodata")))
        else:
            ctx = Context("elf-object", drel=data_relocations(objdump, path))
        ctx.incoming = incoming_targets(funcs, ctx.kind, syms)
        findings += decode_findings(funcs)
        dead = set() if linked else unreferenced(objdump, path, funcs, local)
    # the functions whose branches and jump tables lead to known places: not
    # those of an object with sections of one name, which objdump does not
    # tell apart (clang -fno-unique-section-names)
    placed = [f for f in funcs if ctx.kind == "image" or "shared names" not in secs.get(f.unit, {})]
    goes_to, at = branch_finder(funcs, ctx.kind, every, secs, exact=True)
    plt = linkage_table(funcs) if linked else {}
    dispatches, targets = [], {}    # {(id(function), index of a jump): addresses of its proven table}
    for f in funcs:
        for i, insn in enumerate(f.insns):
            if is_jump(insn) and insn.ops.startswith("*%"):
                d = jump_table_dispatch(f, i, ctx.incoming_for(f))
                if d is None:
                    continue
                dispatches.append((f, i, d))
                c = ctx
                if c.kind == "elf-object":
                    c = Context("elf-object", syms=syms.get(f.unit, {}), drel=ctx.drel.get(f.unit, {}))
                    c.incoming = ctx.incoming
                targets[id(f), i] = table_targets(f, i, c)
    entries = table_entries(placed, ctx, every, at, dispatches, targets)
    findings += table_findings(ctx.kind, dispatches, entries)
    cases, unknown, parts, reached = entered(placed, goes_to, entries)
    by_name = {}
    for f in funcs:
        for a in f.aliases:
            by_name.setdefault((f.unit, a), f)
        # branch targets: offsets within a section (sections start at 0 in objects)
        by_name.setdefault((f.unit, f.section, f.section_number, f.addr), f)

    for f in funcs:
        w = f.wide_isa
        for insn in f.insns:
            ext = extension(insn)
            if ext is None:
                continue
            if w and ext in allowed_wide:
                continue
            where = "in the 8-lane backend" if w else "outside the 8-lane backend"
            findings.append(("isa", f, insn, f"{ext} {where}"))

    for f in funcs:
        w = f.w8_flow
        needs = [(i, alignment_required(insn)) for i, insn in enumerate(f.insns)]
        needs = [(i, a) for i, a in needs if a and (w or a >= 32)]
        if not needs:
            continue
        entry, final = {"rsp": frozenset({8, 24})}, ctx.kind == "image"
        flows = [dataflow(f, entry, lambda insn, st: stack_transfer(insn, st, final), stack_join)]
        if id(f) in cases or id(f) in unknown:
            # once more, with what tables and other code enter. An access must
            # be proven in both, so that one which only such an entry reaches
            # stays not proven. This one ends at calls that do not return: an
            # unknown state in a cold part must not run into the code behind
            def transfer(insn, st, f=f):
                stops = insn.mnem.startswith("call") and no_return(f, insn, plt)
                return None if stops else stack_transfer(insn, st, final)
            flows.append(dataflow(f, entry, transfer, stack_join, 0, cases.get(id(f), ()), unknown.get(id(f), ())))
        usyms, usecs = syms.get(f.unit, {}), secs.get(f.unit, {})
        for i, a in needs:
            insn = f.insns[i]
            disp, mem_base, index, _ = insn.mem or (None, None, None, None)
            d = imm(disp) if disp else 0
            ok, why = False, ""
            if insn.mem is None or SEGMENT.search(insn.ops) or (insn.relocs and not final and mem_base != "%rip"):
                why = "an absolute, segment or relocated address"
            elif mem_base == "%rip":
                t = rip_target(insn, usyms, usecs, linked or map_file is not None)
                if t is None:
                    why = "RIP-relative target not resolved"
                else:
                    salign, off = t
                    ok = salign >= a and off % a == 0
                    why = f"RIP-relative offset {off:#x} in a 2**{salign.bit_length() - 1} section"
            elif mem_base and not index and flows[0][i] is not None:
                sts = [before[i].get(reg(mem_base), TOP) for before in flows if before[i] is not None]
                st = TOP if TOP in sts else frozenset().union(*sts)
                if st is TOP:
                    why = f"{mem_base} not a tracked stack address"
                else:
                    ok = all((x + d) % a == 0 for x in st)
                    why = f"{mem_base}+{d} with {mem_base} = {sorted(st)} mod 32"
            else:
                why = "address not provable"
            if not ok:
                findings.append(("align", f, insn, f"{a}-byte aligned access: {why}"))

    if check_transitions:
        def local_jt(f, i):
            t = targets.get((id(f), i))
            return t is not None and all(f.addr <= a < f.span_end() for a in t)
        live = [f for f in funcs if (f.unit, f.name) not in dead]
        found = transitions(live, by_name, local_jt, plt)
        # by places: first the returns, by the symbols that the proofs go by,
        # then the whole rule, by all symbols and jump tables. The second does
        # not stand in for the first: a function that more code is found to
        # call returns less often to code out of sight
        known = {id(f) for f in live} | reached
        for more in (transitions_by_place(live, branch_finder(funcs, ctx.kind, syms, secs)[0], local_jt, plt),
                     transitions_by_place([f for f in placed if id(f) in known], goes_to, local_jt, plt, cases, parts)):
            reported = {(f.unit, f.name, insn.addr) for _, f, insn, _ in found}
            found += [x for x in more if (x[1].unit, x[1].name, x[2].addr) not in reported]
        findings += found
    # the number of functions with instructions, so that output this parser
    # does not understand cannot pass as a clean result
    names = {a for f in funcs if f.insns for a in f.aliases}
    return sum(1 for f in funcs if f.insns), findings, names


def transitions(funcs, by_name, local_jt=lambda f, i: False, plt=None):
    """the findings of the transition rule, calls and jumps followed to the
    function they name (callee()), or that objdump shows; what that misses:
    transitions_by_place()"""
    plt = plt or {}
    wfuncs = [f for f in funcs if f.wide_flow]
    if not wfuncs:
        return []
    key = lambda f: (f.unit, f.name)
    # code that also has a baseline name is reached from baseline code
    callers = {key(f): (set() if f.wide_isa else {False}) for f in wfuncs}
    for f in funcs:
        for insn in f.insns:
            if insn.mnem.startswith("call") or is_jump(insn):
                t = callee(f, insn, by_name)
                if t is not None and t.wide_flow:
                    callers[key(t)].add(f.wide_flow)
    # entry functions are reached from other code (or from nowhere we can see)
    entry_state = {k: ({"C"} if (False in c or not c) else set()) for k, c in callers.items()}
    exit_state = {k: set() for k in callers}
    findings = {}
    addrs = {key(f): index_by_addr(f) for f in wfuncs}

    for _ in range(50):
        changed = False
        for f in wfuncs:
            k = key(f)
            st0 = frozenset(entry_state[k]) or frozenset({"C"})

            def transfer(insn, s, f=f):
                m = insn.mnem
                if m in ("vzeroupper", "vzeroall"):
                    return frozenset({"C"})
                if insn.enc in ("vex", "evex") and YMM.search(insn.ops):
                    return frozenset({"D"})
                if m.startswith("call"):
                    t = callee(f, insn, by_name)
                    if t is not None and t.wide_flow:
                        return frozenset(exit_state[key(t)]) or s
                return s

            before = dataflow(f, st0, transfer, lambda a, b: a | b)
            for i, insn in enumerate(f.insns):
                s = before[i]
                if s is None:
                    continue
                m = insn.mnem
                dirty = "D" in s
                if insn.enc == "legacy" and XMM.search(insn.ops) and dirty:
                    findings[(k, insn.addr)] = ("transition", f, insn,
                                                "legacy SSE instruction while the upper ymm state may be dirty")
                # also conditional: the taken edge leaves, the fall-through stays
                tail = is_jump(insn) and not indirect(insn) and (
                    branch_reloc(insn) is not None
                    or (insn.target is not None and insn.target not in addrs[k]))
                if is_jump(insn) and indirect(insn) and dirty and not local_jt(f, i):
                    # a jump table or a tail call (e.g. through the import
                    # table): not provably local, so the state must be clean
                    findings[(k, insn.addr)] = ("transition", f, insn,
                                                "indirect jump while the upper ymm state may be dirty")
                if m.startswith("call") or tail:
                    t = callee(f, insn, by_name)
                    if t is not None and t.wide_flow:
                        new = entry_state[key(t)] | s
                        if new != entry_state[key(t)]:
                            entry_state[key(t)] = set(new); changed = True
                        if tail:
                            ex = exit_state[k] | exit_state[key(t)]
                            if ex != exit_state[k]:
                                exit_state[k] = ex; changed = True
                    elif dirty and called_symbol(f, insn, plt) not in NO_SSE_HELPERS:
                        what = "tail jump" if tail else "call"
                        findings[(k, insn.addr)] = ("transition", f, insn,
                                                    f"{what} to non-8-lane code while the upper ymm state may be dirty")
                if m in RET:
                    if dirty and (False in callers[k] or not callers[k]):
                        findings[(k, insn.addr)] = ("transition", f, insn,
                                                    "return to non-8-lane code while the upper ymm state may be dirty")
                    ex = exit_state[k] | s
                    if ex != exit_state[k]:
                        exit_state[k] = set(ex); changed = True
        if not changed:
            break
    return list(findings.values())


def transitions_by_place(funcs, goes_to, local_jt=lambda f, i: False, plt=None, cases=None, parts=None):
    """the findings of the transition rule that transitions() misses, which
    joins a function's callers and knows what a branch names, not where it
    goes. Here it leads to a place, an address in a function (goes_to:
    branch_finder()).

    The code from an address of an 8-lane function on, entered with the upper
    state clean (C) or dirty (D), has a set of states it can return with
    ('exits'): its own, and those of the code it jumps to and, after a call,
    of the code it called. They are computed until nothing changes; a call
    whose exits are still empty leads nowhere yet.

    Returns: an 8-lane function reached by a tail jump returns to the caller
    of the function that jumped. The entries whose returns leave the 8-lane
    code are followed: the places that other code calls, jumps to or names in
    a jump table (clean, by contract), the starts of the functions that
    nothing in sight calls or that other code names in a call or jump not
    followed (from another member of an archive), and through their tail
    jumps.

    With cases and parts (entered()), legacy SSE code, and calls and jumps
    that leave the 8-lane code, are findings too: on every path from those
    entries, and from the start of every 8-lane function, entered clean
    (functions that only call each other have no other entry). A jump through
    a table then goes to the cases that the function's tables name, and, like
    a tail jump, into parts of other functions."""
    whole = cases is not None       # (the rule, not the returns alone)
    plt, cases, parts = plt or {}, cases or {}, parts or {}
    wide = [f for f in funcs if f.wide_flow]
    by_id, index = {id(f): f for f in wide}, {id(f): index_by_addr(f) for f in wide}
    exits, order = {}, []           # {(function, address, state): states}, its keys

    def enter(g, a, states):
        """the keys of g's code from a on, entered with the states"""
        keys = [(id(g), a, s) for s in sorted(states)]
        for key in keys:
            if key not in exits:
                exits[key] = set()
                order.append(key)
        return keys

    def code_at(f, insn):
        g, a = goes_to(f, insn)
        return (g, a) if g is not None and id(g) in index and a in index[id(g)] else (None, None)

    def stays(f, i):
        """whether the jump f.insns[i] stays in f, where dataflow() follows it"""
        insn = f.insns[i]
        return local_jt(f, i) if indirect(insn) else branch_reloc(insn) is None and insn.target in index[id(f)]

    def walk(key):
        """(the states before each instruction, the exits, the keys jumped to)"""
        f, out, tails = by_id[key[0]], set(), []

        def transfer(insn, s):
            if insn.mnem in ("vzeroupper", "vzeroall"):
                return frozenset({"C"}) if s else s
            if insn.enc in ("vex", "evex") and YMM.search(insn.ops):
                return frozenset({"D"}) if s else s
            if not insn.mnem.startswith("call"):
                return s
            g, a = code_at(f, insn)
            if g is None:
                return frozenset() if no_return(f, insn, plt) else s
            return frozenset(x for k in enter(g, a, s) for x in exits[k])

        before = dataflow(f, frozenset({key[2]}), transfer, lambda a, b: a | b, index[key[0]][key[1]],
                          cases.get(key[0], ()) if whole else None)
        for i, insn in enumerate(f.insns):
            s = before[i]
            if not s or not (insn.mnem in RET or is_jump(insn)):
                continue
            if is_jump(insn):
                if stays(f, i):
                    continue
                g, a = code_at(f, insn)
                places = [(g, a)] if g is not None else []
                if indirect(insn) and through_table(insn):
                    places += [place for place in parts.get(key[0], ()) if id(place[0]) in index]
                keys = [k for place in places for k in enter(*place, s)]
                tails += keys
                out.update(x for k in keys for x in exits[k])
                if g is not None or no_return(f, insn, plt):
                    continue
            out |= s                                # a return, or a jump to other code
        return before, out, tails

    called, named = set(), set()
    for f in funcs:
        for insn in f.insns:
            if is_jump(insn) or insn.mnem.startswith("call"):
                g, a = code_at(f, insn)
                if g is None and not f.wide_flow:
                    named.update(sym for _, _, sym, _ in insn.relocs)
                if g is None or g is f:
                    continue                        # (a loop, a recursive call)
                if not f.wide_flow:
                    enter(g, a, "C")
                if a == g.addr or insn.mnem.startswith("call"):
                    called.add(id(g))               # (else a part that jumps back)
        for g, a in parts.get(id(f), ()):
            if id(g) in index and not f.wide_flow:
                enter(g, a, "C")
    for f in wide:
        if f.insns and (id(f) not in called or not f.wide_isa or named.intersection(f.aliases)):
            enter(f, f.insns[0].addr, "C")
    leaving = list(order)
    for f in wide if whole else ():
        if f.insns:
            enter(f, f.insns[0].addr, "C")
    walked, changed = {}, True
    while changed:                                  # (the sets only grow)
        changed, n = False, len(order)
        for key in list(order):
            walked[key] = walk(key)
            if not walked[key][1] <= exits[key]:
                exits[key] |= walked[key][1]
                changed = True
        changed = changed or len(order) > n
    findings = {}

    def dirty(f, insn, what):
        findings[(id(f), insn.addr)] = ("transition", f, insn, f"{what} while the upper ymm state may be dirty")

    for key in order if whole else ():
        before, f = walked[key][0], by_id[key[0]]
        for i, insn in enumerate(f.insns):
            if not before[i] or "D" not in before[i]:
                continue
            if insn.enc == "legacy" and XMM.search(insn.ops):
                dirty(f, insn, "legacy SSE instruction")
            elif (insn.mnem.startswith("call") or is_jump(insn) and not stays(f, i)) \
                    and code_at(f, insn)[0] is None and called_symbol(f, insn, plt) not in NO_SSE_HELPERS:
                dirty(f, insn, "call to non-8-lane code" if not is_jump(insn) else
                      "indirect jump" if indirect(insn) else "tail jump to non-8-lane code")
    for key in leaving:                             # (grows)
        before, _, tails = walked[key]
        leaving.extend(k for k in dict.fromkeys(tails) if k not in leaving)
        f = by_id[key[0]]
        for i, insn in enumerate(f.insns):
            if insn.mnem in RET and before[i] and "D" in before[i]:
                dirty(f, insn, "return to non-8-lane code")
    return list(findings.values())


# Calls these may make with a dirty upper state: runtime helpers that
# execute no SSE instructions (stack probes, the stack protector and its
# failure path, assertion failures, which do not return).
NO_RETURN = {"__stack_chk_fail", "__stack_chk_fail_local", "__report_gsfailure", "__assert_fail", "_assert",
             "_wassert", "abort"}
NO_SSE_HELPERS = NO_RETURN | {"__chkstk", "___chkstk_ms", "__security_check_cookie"}


def called_symbol(f, insn, plt):
    """the symbol a call or jump of f names, also through the linkage table"""
    return plt.get((f.unit, insn.target), call_symbol(insn))


def no_return(f, insn, plt):
    """whether an instruction of f is a call of, or a jump to, a function that does not return"""
    return (insn.mnem.startswith("call") or is_jump(insn)) and called_symbol(f, insn, plt) in NO_RETURN


def call_symbol(insn):
    for off, rtype, sym, addend in insn.relocs:
        return sym[:-4] if sym.endswith("@plt") else sym
    if insn.target_name:
        return insn.target_name
    t = re.search(r"<([^>+@]+)(@plt)?(\+0x[0-9a-f]+)?>", insn.ops)
    return t.group(1) if t and not t.group(3) else None


# the sections of a linked program's linkage table (x86-64 ELF)
PLT_SECTIONS = (".plt", ".plt.got", ".plt.sec", ".plt.bnd")


def linkage_table(funcs):
    """{(unit, address): symbol} of the entries of a linked program's linkage
    table, which objdump names symbol@plt and mold symbol$plt: a jump through
    a pointer and no SSE code"""
    return {(f.unit, f.addr): re.sub(r"[@$]plt$", "", f.name) for f in funcs if f.section in PLT_SECTIONS
            and any(is_jump(insn) and indirect_exit(insn) for insn in f.insns)
            and not any(XMM.search(insn.ops) for insn in f.insns)}


def callee(f, insn, by_name):
    """the called Function for a direct call or jump, if known"""
    for off, rtype, sym, addend in insn.relocs:
        name = sym[len(".text."):] if sym.startswith(".text.") else sym
        t = by_name.get((f.unit, name))
        if t is not None:
            return t
    if insn.target_name:
        return by_name.get((f.unit, insn.target_name))
    if insn.target is not None and not insn.relocs:
        t = by_name.get((f.unit, f.section, f.section_number, insn.target))
        if t is not None and t is not f:
            return t
    return None


# ---------------------------------------------------------------------------

def report(path, checked, findings):
    if checked == 0:
        print(f"{path}: no instructions disassembled")
        return 1
    if findings:
        print(f"{path}: {len(findings)} findings:")
        for code, f, insn, msg in findings:
            print(f"  {code}: {f.name}+{insn.addr - f.addr:#x}: {msg}: {insn.text.split('#')[0].strip()}")
        return 1
    print(f"{path}: OK ({checked} functions)")
    return 0


def matched(expect, found):
    """whether every expectation, (rule, function, words of the finding's
    text), has a finding of its own among found, (rule, function, text)"""
    owner = {}                      # {index of a finding: the expectation it is for}

    def place(e, tried):
        """give the expectation a finding, a free one or one whose own expectation has another"""
        code, name, *words = expect[e]
        fits = [k for k, f in enumerate(found) if f[:2] == (code, name) and " ".join(words) in f[2] and k not in tried]
        k = next((k for k in fits if k not in owner), None)
        if k is None:
            tried.update(fits)
            k = next((k for k in fits if place(owner[k], tried)), None)
        if k is not None:
            owner[k] = e
        return k is not None
    return all(place(e, set()) for e in range(len(expect)))


def compare(label, expect, result, entries=()):
    """result: check_file()'s; entries: functions that must have been audited
    (so that a fixture without findings cannot pass by auditing nothing)"""
    checked, findings, names = result
    missing = [e for e in entries if e not in names]
    if checked == 0 or missing:
        print(f"FAIL {label}: {checked} functions audited, missing {missing}")
        return 1
    got = sorted((code, f.name) for code, f, _, _ in findings)
    if got == sorted(e[:2] for e in expect) and matched(expect, [(code, f.name, msg) for code, f, _, msg in findings]):
        print(f"ok   {label}: {got if got else 'no findings'}")
        return 0
    print(f"FAIL {label}: expected {expect}, got {got}")
    for code, f, insn, msg in findings:
        print(f"    {code}: {f.name}: {msg}: {insn.text.split('#')[0].strip()}")
    return 1


def self_test(objdump, cc, cc_args, allowed, linker=None):
    """assemble the fixtures in tests/isa_audit and compare the findings
    with each fixture's '// expect:' lines: rule and function, and words of
    the text where another finding in the function could stand in for the one
    meant; with linker, also link each COFF fixture into a DLL and audit that
    by its map"""
    fixdir = os.path.join(HERE, "isa_audit")
    status, n, empty_map_checked, elf = 0, 0, False, False
    with tempfile.TemporaryDirectory() as tmp:
        # object headers: only MSVC /GL and LLVM bitcode objects are skipped
        anon = b"\x00\x00\xff\xff\x01\x00\x64\x86" + b"\x00" * 4
        for head, kind in ((anon + IL_MAGIC, "il"), (anon[:4] + b"\x02\x00" + anon[6:] + BIGOBJ_MAGIC, "bigobj"),
                           (anon + bytes(16), "other"), (b"BC\xc0\xde" + bytes(28), "bitcode"),
                           (b"\xde\xc0\x17\x0b" + bytes(28), "bitcode"), (b"\x64\x86" + bytes(30), "other")):
            p = os.path.join(tmp, "head.obj")
            with open(p, "wb") as fh:
                fh.write(head + bytes(64))
            got = object_kind(p)
            if got != kind:
                print(f"FAIL object header: expected {kind}, got {got}"); status = 1
        print("ok   object headers")
        for name in sorted(os.listdir(fixdir)):
            if not name.endswith(".S"):
                continue
            n += 1
            src = os.path.join(fixdir, name)
            obj = os.path.join(tmp, name[:-2] + ".obj")
            subprocess.run([*cc, *cc_args, "-c", src, "-o", obj], check=True)
            # "expect-coff:" lines add findings for PE/COFF objects only;
            # "expect-image:" lines, if any, replace all for the linked DLL
            formats = objdump_header(objdump, obj)[0]
            coff = any(f.startswith(("pe-", "pei-")) or "coff" in f for f in formats)
            elf = any(f.startswith("elf") for f in formats)
            lines = open(src).read().splitlines()

            def expected(prefixes):
                return sorted(tuple(l.split(":", 1)[1].split()) for l in lines
                              if l.startswith(prefixes) and l.split(":", 1)[1].strip() != "none")
            prefixes = ("// expect:", "// expect-coff:") if coff else ("// expect:",)
            entries = [l.split()[1] for l in lines if l.strip().startswith(".globl")]
            status |= compare(name, expected(prefixes), check_file(objdump, obj, allowed), entries)
            # "expect-marker:" lines: the result of the ISA marker check
            # (where the audit is required, a skip fails)
            for want in (l.split(":", 1)[1].strip() for l in lines if l.startswith("// expect-marker:")):
                for required in (False, True):
                    got = marker_status(isa_markers([obj]), False, required)
                    got = {77: "skip", 1: "fail", None: "audit"}[got]
                    expect = "fail" if required and want == "skip" else want
                    label = f"{name} marker{' (audit required)' if required else ''}"
                    if got != expect:
                        print(f"FAIL {label}: expected {expect}, got {got}"); status = 1
                    else:
                        print(f"ok   {label}: {got}")
            if linker and coff and not any(l.startswith("// no-image:") for l in lines):
                dll, mp = os.path.join(tmp, name[:-2] + ".dll"), os.path.join(tmp, name[:-2] + ".map")
                subprocess.run([linker, "/nologo", "/dll", "/noentry", "/nodefaultlib", "/opt:noref",
                                "/opt:noicf", "/force:unresolved", "/ignore:4006", "/ignore:4088",
                                f"/map:{mp}", f"/out:{dll}", obj], check=False, capture_output=True)
                if not os.path.exists(mp):
                    print(f"FAIL {name}: {linker} produced no map"); status = 1; continue
                image = expected(("// expect-image:",)) if any(
                    l.startswith("// expect-image:") for l in lines) else expected(prefixes)
                status |= compare(name + " (DLL)", image,
                                  check_file(objdump, dll, allowed, map_file=mp), entries)
                if not empty_map_checked:
                    # control: a map without functions audits nothing
                    empty = os.path.join(tmp, "empty.map")
                    with open(empty, "w") as fh:
                        fh.writelines(l for l in open(mp) if "Publics by Value" not in l
                                      and not re.match(r"^\s*[0-9a-f]{4}:[0-9a-f]{8}\s+\S+\s+[0-9a-f]{8,16}\s", l))
                    if check_file(objdump, dll, allowed, map_file=empty)[0] != 0:
                        print("FAIL empty map: functions audited"); status = 1
                    else:
                        print("ok   empty map: nothing audited (report() fails such a run)")
                    empty_map_checked = True
        status |= self_test_same_names(objdump, cc, cc_args, allowed, tmp, elf)
        status |= self_test_archives(objdump, cc, cc_args, allowed, tmp)
        # pffft.c's marker of the copy (--require-if-v3): read from a file's
        # bytes
        for text, want in ((".asciz \"pffft-v3-copy:used\"", True), (".asciz \"pffft-v3-copy\"", False),
                           (".asciz \"pffft-v3-copy:built\"", False)):
            src, obj = os.path.join(tmp, "v3marker.S"), os.path.join(tmp, "v3marker.obj")
            with open(src, "w") as fh:
                fh.write(f".data\n{text}\n")
            subprocess.run([*cc, *cc_args, "-c", src, "-o", obj], check=True)
            if holds([obj], V3_USED_MARKER) != want:
                print(f"FAIL 4-lane FMA copy used marker: expected {want}"); status = 1
        print("ok   4-lane FMA copy used marker")
        status |= self_test_v3_object(objdump, cc, cc_args, allowed, tmp)
        status |= self_test_wide_object(objdump, cc, cc_args, allowed, tmp)
        if elf:
            status |= self_test_linkage_table(objdump, cc, cc_args, tmp)
            status |= self_test_linked(objdump, cc, cc_args, allowed, tmp)
            status |= self_test_lto(objdump, cc, cc_args, tmp)
        else:
            print("skip link-time optimization (not ELF)")
        status |= self_test_map_library()
        status |= self_test_report()
        status |= self_test_matched()
        if linker and not elf:
            status |= self_test_map_images(objdump, cc, cc_args, linker, tmp)
        else:
            print("skip linked images of named libraries (no --linker, or not COFF)")
        status |= self_test_fma(objdump, cc, cc_args, tmp)
    if n == 0:
        print("no fixtures found"); status = 1
    return status


def self_test_v3_object(objdump, cc, cc_args, allowed, tmp):
    """--v3-object: the object of a build without the copy (data only, no
    marker) is skipped, which the audit of its functions alone would fail
    (no instructions); with the copy's marker, or with code, it is not"""
    status = 0
    cases = (
        ("data only", ".section .rodata\n.long 0\n", True),
        ("data and the marker", '.section .rodata\n.long 1\n.asciz "pffft-v3-copy:built"\n', False),
        ("code", ".text\n.globl base_v3_code\nbase_v3_code:\nret\n.section .rodata\n.long 0\n", False),
    )
    for name, text, want in cases:
        src, obj = os.path.join(tmp, "v3object.S"), os.path.join(tmp, "v3object.obj")
        with open(src, "w") as fh:
            fh.write(text)
        subprocess.run([*cc, *cc_args, "-c", src, "-o", obj], check=True)
        got = v3_object_without_copy(objdump, obj)
        checked = check_file(objdump, obj, allowed)[0]
        if got != want or (want and checked != 0):
            print(f"FAIL 4-lane FMA object, {name}: skipped {got}, expected {want} ({checked} functions)")
            status = 1
        else:
            print(f"ok   4-lane FMA object, {name}: {'skipped' if got else 'audited'}")
    # with --skip-empty --all-il-ok: an object without machine code (an LLVM
    # bitcode header) and the data-only object of the copy pass (as the
    # bitcode one alone does); the data-only one alone, or not named by
    # --v3-object, does not, each for its own reason (the data-only object
    # carries the library's baseline ISA marker, so that the audit gets past
    # the marker check to them)
    src, v3 = os.path.join(tmp, "v3data.S"), os.path.join(tmp, "v3data.obj")
    with open(src, "w") as fh:
        fh.write(cases[0][1] + '.asciz "pffft-isa-x86-64:baseline,fma=on"\n')
    subprocess.run([*cc, *cc_args, "-c", src, "-o", v3], check=True)
    bitcode = os.path.join(tmp, "bitcode.obj")
    with open(bitcode, "wb") as fh:
        fh.write(b"BC\xc0\xde" + bytes(60))
    runs = (("bitcode", [bitcode], 0, None),
            ("bitcode and the data-only copy object", ["--v3-object", v3, bitcode, v3], 0, None),
            ("the data-only copy object alone", ["--v3-object", v3, v3], 1, "no file held machine code"),
            ("bitcode and the data-only object unnamed", [bitcode, v3], 1, "no instructions disassembled"))
    env = {k: v for k, v in os.environ.items() if k != "PFFFT_REQUIRE_ISA_AUDIT"}
    for name, args, want, reason in runs:
        run_ = subprocess.run([sys.executable, os.path.abspath(__file__), "--objdump", objdump, "--skip-empty",
                               "--all-il-ok", *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                              env=env)
        if run_.returncode != want or (reason and reason not in run_.stdout):
            print(f"FAIL --all-il-ok, {name}: exit {run_.returncode}, expected {want} ({reason or 'no failure'})")
            status = 1
        else:
            print(f"ok   --all-il-ok, {name}: exit {run_.returncode}{' (' + reason + ')' if reason else ''}")
    return status


def audit_runs(objdump, runs, label):
    """runs of this script: (name, arguments, exit status, text its output
    must hold or None), without PFFFT_REQUIRE_ISA_AUDIT"""
    status = 0
    env = {k: v for k, v in os.environ.items() if k != "PFFFT_REQUIRE_ISA_AUDIT"}
    for name, args, want, reason in runs:
        run_ = subprocess.run([sys.executable, os.path.abspath(__file__), "--objdump", objdump, *args],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env)
        if run_.returncode != want or (reason and reason not in run_.stdout):
            print(f"FAIL {label}, {name}: exit {run_.returncode}, expected {want} ({reason or 'no failure'})")
            print("    " + run_.stdout.strip().replace("\n", "\n    "))
            status = 1
        else:
            print(f"ok   {label}, {name}: exit {run_.returncode}{' (' + reason + ')' if reason else ''}")
    return status


def self_test_wide_object(objdump, cc, cc_args, allowed, tmp):
    """--wide-object and --require-if-wide: MSVC's 8-lane object of a build
    without the backend (its marker, data only) is skipped and its entries
    are not required; any other object, an empty one without the marker
    too, is audited, and the entries are required"""
    status = 0
    marker = '.asciz "pffft-w8-object:disabled"\n'
    isa = '.asciz "pffft-isa-x86-64:baseline,fma=on"\n'
    fma_on = '.asciz "pffft-w8-object:fma=on"\n'
    texts = {
        "disabled": ".section .rodata\n.long 0\n" + marker + isa,
        "empty": ".section .rodata\n.long 0\n" + isa,
        "disabled with code": ".text\n.globl base_w8_code\nbase_w8_code:\nret\n.section .rodata\n" + marker,
        "code": ".text\n.globl pffft_w8_new_setup\npffft_w8_new_setup:\nret\n.globl pffft_w8_transform\n"
                "pffft_w8_transform:\nret\n.section .rodata\n.long 0\n" + fma_on,
        # the library's objects: its entries, with or without the 8-lane ones
        "library": ".text\n.globl pffft_new_setup\npffft_new_setup:\nret\n.globl pffft_transform\n"
                   "pffft_transform:\nret\n.section .rodata\n" + isa,
        "library with 8 lanes": ".text\n.globl pffft_new_setup\npffft_new_setup:\nret\n.globl pffft_transform\n"
                                "pffft_transform:\nret\n.globl pffft_w8_new_setup\npffft_w8_new_setup:\n"
                                "vzeroupper\nret\n.globl pffft_w8_transform\npffft_w8_transform:\nvzeroupper\nret\n"
                                ".section .rodata\n" + isa,
    }
    obj = {}
    for k, (name, text) in enumerate(texts.items()):
        src, obj[name] = os.path.join(tmp, f"wide{k}.S"), os.path.join(tmp, f"wide{k}.obj")
        with open(src, "w") as fh:
            fh.write(text)
        subprocess.run([*cc, *cc_args, "-c", src, "-o", obj[name]], check=True)
    for name, want in (("disabled", True), ("empty", False), ("disabled with code", False), ("code", False)):
        got = wide_object_disabled(objdump, obj[name])
        checked = check_file(objdump, obj[name], allowed)[0]
        if got != want or (want and checked != 0):
            print(f"FAIL 8-lane object, {name}: skipped {got}, expected {want} ({checked} functions)")
            status = 1
        else:
            print(f"ok   8-lane object, {name}: {'skipped' if got else 'audited'}")
    bitcode = os.path.join(tmp, "wide_bitcode.obj")
    with open(bitcode, "wb") as fh:
        fh.write(b"BC\xc0\xde" + bytes(60))
    v3 = os.path.join(tmp, "v3data.obj")  # self_test_v3_object's data-only copy object
    disabled, empty, code = obj["disabled"], obj["empty"], obj["code"]
    lib, lib8 = obj["library"], obj["library with 8 lanes"]
    need = ["--require-if-wide", "pffft_w8_new_setup,pffft_w8_transform"]
    il = ["--skip-empty", "--all-il-ok"]
    runs = (
        # the object audit (MSVC, LTCG: the library's objects without machine code)
        ("bitcode and the disabled 8-lane object", [*il, "--wide-object", disabled, bitcode, disabled], 0, None),
        ("bitcode, the disabled 8-lane object and the data-only copy object",
         [*il, "--wide-object", disabled, "--v3-object", v3, bitcode, disabled, v3], 0, None),
        ("the disabled 8-lane object alone", [*il, "--wide-object", disabled, disabled], 1,
         "no file held machine code"),
        ("bitcode and the disabled 8-lane object unnamed", [*il, bitcode, disabled], 1,
         "no instructions disassembled"),
        ("bitcode and an empty 8-lane object without the marker", [*il, "--wide-object", empty, bitcode, empty], 1,
         "no instructions disassembled"),
        ("machine code and the disabled 8-lane object", [*il, "--wide-object", disabled, lib, disabled], 0, None),
        # the image audit: the 8-lane entries where the object has the backend
        ("the 8-lane entries with the backend's object", [*need, "--wide-object", code, lib8], 0, None),
        ("no 8-lane entries, the disabled object", [*need, "--wide-object", disabled, lib], 0, None),
        ("no 8-lane entries, the backend's object", [*need, "--wide-object", code, lib], 1,
         "required functions not audited"),
        ("no 8-lane entries, an empty object without the marker", [*need, "--wide-object", empty, lib], 1,
         "required functions not audited"),
        # (with code, the object needs its FMA record, which it lacks)
        ("no 8-lane entries, the disabled object with code", [*need, "--wide-object", obj["disabled with code"], lib],
         1, "holds no FMA record"),
        ("--require-if-wide without --wide-object", [*need, lib], 2, None),
    )
    return status | audit_runs(objdump, runs, "8-lane object")


def write_archive(path, objects, form="GNU"):
    """an archive of the objects, their names in the table of long ones, each
    ended as GNU ar does, or with a NUL ("COFF", llvm-ar's), or before the
    contents ("BSD")"""
    def member(name, contents):
        return b"%-48s%-10d`\n" % (name, len(contents)) + contents + b"\n" * (len(contents) % 2)
    table, members = b"", b""
    for obj in objects:
        name = os.fsencode(os.path.basename(obj))
        with open(obj, "rb") as fh:
            contents = fh.read()
        if form == "BSD":
            name += bytes(-len(name) % 8)
            members += member(b"#1/%d" % len(name), name + contents)
        else:
            members += member(b"/%d" % len(table), contents)
            table += name + (b"/\n" if form == "GNU" else b"\0")
    with open(path, "wb") as fh:
        fh.write(ARCHIVE_MAGIC + (member(b"__.SYMDEF", bytes(8)) if form == "BSD" else member(b"//", table)) + members)
    return path


def self_test_archives(objdump, cc, cc_args, allowed, tmp):
    """archives: their members as written, and the audit of one with a single
    member, which is that of the object; a thin one is refused"""
    status = 0
    d = os.path.join(tmp, "archives")
    os.makedirs(d)
    objects = []
    for name in ("isa_bits_outside", "align_frame_ok"):
        objects.append(os.path.join(d, f"__.SYMDEF_{name}.obj"))    # (not BSD's symbols)
        subprocess.run([*cc, *cc_args, "-c", os.path.join(HERE, "isa_audit", name + ".S"), "-o", objects[-1]], check=True)
    want = [(os.path.basename(o), open(o, "rb").read()) for o in objects]
    for label in ("GNU", "COFF", "BSD"):
        if [m[:2] for m in archive_members(write_archive(os.path.join(d, label + ".a"), objects, label))[0]] != want:
            print(f"FAIL archive members, {label} names"); status = 1
        else:
            print(f"ok   archive members, {label} names")
    one = [sorted((code, f.name) for code, f, _, _ in check_file(objdump, p, allowed)[1])
           for p in (objects[0], write_archive(os.path.join(d, "one.a"), objects[:1]))]
    if not one[0] or one[0] != one[1]:
        print(f"FAIL an archive of one member: expected {one[0]}, got {one[1]}"); status = 1
    else:
        print(f"ok   an archive of one member: {one[1]}")
    # an entry that baseline code of another member calls (pffft.c, for the
    # 4-lane FMA transforms), and 8-lane code of its own
    calls = []
    for name, code in (("caller", "base_x:\ncall pffft_v3_x\nret\n"),
                       ("entry", "pffft_v3_x:\njmp pffft_v3_x_leaf\npffft_v3_x_leaf:\nvaddps %ymm0, %ymm0, %ymm0\nret\n"
                                 ".globl w8_x\nw8_x:\ncall pffft_v3_x\nvzeroupper\nret\n")):
        src, obj = os.path.join(d, name + ".S"), os.path.join(d, name + ".obj")
        with open(src, "w") as fh:
            fh.write(f".text\n.globl {code.split(':')[0]}\n{code}")
        subprocess.run([*cc, *cc_args, "-c", src, "-o", obj], check=True)
        calls.append(obj)
    status |= compare("an entry called by another member", [("transition", "pffft_v3_x_leaf")],
                      check_file(objdump, write_archive(os.path.join(d, "calls.a"), calls), allowed))
    thin = os.path.join(d, "thin.a")
    with open(thin, "wb") as fh:
        fh.write(b"!<thin>\n")
    return status | audit_runs(objdump, (("thin", ["--lto-image", thin, thin], 1, "a thin archive"),), "archives")


def self_test_linkage_table(objdump, cc, cc_args, tmp):
    """linkage_table() (ELF): its entries, by the symbols they are for, and no
    other code in the section"""
    src, obj = os.path.join(tmp, "plt.S"), os.path.join(tmp, "plt.obj")
    with open(src, "w") as fh:
        fh.write('.section .plt,"ax",@progbits\nabort$plt:\nendbr64\njmp *abort@GOTPCREL(%rip)\n'
                 "__assert_fail$plt:\naddps %xmm0, %xmm0\njmp *abort@GOTPCREL(%rip)\n_assert$plt:\nret\n")
    subprocess.run([*cc, *cc_args, "-c", src, "-o", obj], check=True)
    got = sorted(linkage_table(parse(objdump, obj)).values())
    print(f"{'ok  ' if got == ['abort'] else 'FAIL'} linkage table: {got}")
    return int(got != ["abort"])


def self_test_linked(objdump, cc, cc_args, allowed, tmp):
    """linked programs (ELF):
    - whose sections share a name (GNU ld's --unique; skipped with a linker
      that has no such option): their addresses tell them apart, so that a
      call behind another function's first return is followed;
    - that keep their relocations: their values are in the instructions, and
      prove what they prove;
    - with a jump table at the end of its section, shorter than the bounds
      check allows (the index has one bit): what there is of it is read"""
    frame = "push %rbp\nmov %rsp, %rbp\nand $-32, %rsp\n"
    names = {"w8_cleans": "vzeroupper\nret\nvaddps %ymm0, %ymm0, %ymm0\nret",
             "w8_calls_behind": "call w8_cleans+4\naddss %xmm1, %xmm1\nvzeroupper\nret"}
    kept = {"w8_masked": "and $w8_mask, %rdi\nvmovaps %ymm0, w8_zero(%rdi)\nvzeroupper\nret"}
    short = {"w8_short": frame + "and $1, %ecx\ncmp $2, %ecx\nja 3f\nmov %ecx, %ecx\nlea 4f(%rip), %rdx\n"
                                 "movslq (%rdx,%rcx,4), %rax\nadd %rdx, %rax\njmp *%rax\n1:\nmov %rsp, %rdi\n2:\n"
                                 "vmovaps %ymm0, (%rdi)\n3:\nvzeroupper\nleave\nret\n"
                                 '.section .rodata,"a"\n4:\n.long 1b-4b\n.long 2b-4b'}
    status = 0
    for label, functions, options, expect in (
            ("sections of one name", names, ["-Wl,--unique=.text"], [("transition", "w8_calls_behind")]),
            ("kept relocations", kept, ["-Wl,--emit-relocs", "-Wl,--defsym=w8_mask=-32", "-Wl,--defsym=w8_zero=0"], []),
            ("a table shorter than its bound", short, [], [("align", "w8_short")])):
        objs, path = [], os.path.join(tmp, "linked")
        for name, code in functions.items():
            objs.append(os.path.join(tmp, name + ".o"))
            with open(objs[-1][:-2] + ".S", "w") as fh:
                fh.write(f".text\n.globl {name}\n.type {name},@function\n{name}:\n{code}\n")
            subprocess.run([*cc, *cc_args, "-c", objs[-1][:-2] + ".S", "-o", objs[-1]], check=True)
        linked = subprocess.run([*cc, *cc_args, "-nostdlib", "-static", "-Wl,--entry=" + next(iter(functions)),
                                 *options, *objs, "-o", path], capture_output=True).returncode == 0
        if functions is names and (not linked or [name for name, _, _ in section_headers(objdump, path)].count(".text") != 2):
            print("skip linked, sections of one name (the linker has no --unique)")
        elif not linked or functions is kept and not any(insn.relocs for f in parse(objdump, path) for insn in f.insns):
            print(f"FAIL linked, {label}: not linked so"); status = 1
        else:
            status |= compare("linked, " + label, expect, check_file(objdump, path, allowed), list(functions))
    return status


def self_test_matched():
    """compare()'s expectations: each has a finding of its own, whatever the
    order, and many of one function take no time"""
    a, b = ("align", "w8_f", "x"), ("align", "w8_f", "x y")
    cases = (([("align", "w8_f", "x"), ("align", "w8_f", "y")], [b, a], True),
             ([("align", "w8_f", "y"), ("align", "w8_f", "y")], [b, a], False),
             ([("align", "w8_f")] * 20 + [("align", "w8_f", "z")], [a] * 21, False),
             ([("align", "w8_f")] * 2000, [a] * 2000, True))
    wrong = [k for k, (expect, found, want) in enumerate(cases) if matched(expect, found) != want]
    print(f"{'FAIL' if wrong else 'ok  '} expectations and findings: {f'cases {wrong}' if wrong else 'matched'}")
    return int(bool(wrong))


def self_test_lto(objdump, cc, cc_args, tmp):
    """--lto-image (ELF): archives of objects as the build's compiler writes
    them with link-time optimization, without machine code (slim, or LLVM
    bitcode) and with it (fat), each audited with programs linked from
    ordinary objects, so that a program can differ from its library"""
    d = os.path.join(tmp, "lto")
    os.makedirs(d)
    entries = "void pffft_new_setup(void) {}\nvoid pffft_transform(void) {}\n"
    record = 'const char record[] __attribute__((used)) = "pffft-isa-x86-64:%s";\n'
    avx = ("typedef float v8 __attribute__((vector_size(32)));\n"
           '__attribute__((target("avx"))) void base_avx(float* p) {\n'
           "    v8 v;\n    __builtin_memcpy(&v, p, 32);\n    v = v + v;\n    __builtin_memcpy(p, &v, 32);\n}\n")
    sources = {
        "library": entries + record % "baseline,fma=on",
        "library with a finding": entries + record % "baseline,fma=on" + avx,
        "no record": entries,
        "no entries": "void other(void) {}\n" + record % "baseline,fma=on",
        "above baseline": entries + record % "above-baseline,fma=on",
        "a finding": avx,
        "a finding in a section": avx.replace('target("avx")', 'target("avx"), section("extra 0")'),
        "data": "const int data = 1;\n",
        # the stack protector's failure path, which 8-lane code may call with
        # the upper ymm state dirty, through the program's linkage table
        # (weak: a linker told to refuse undefined symbols takes it)
        "stack protector": ('__asm__(".weak __stack_chk_fail\\n.text\\n.globl w8_protected\\nw8_protected:\\n"\n'
                            '        "vaddps %ymm0, %ymm0, %ymm0\\n"\n'
                            '        "test %edi, %edi\\nje 1f\\ncall __stack_chk_fail@PLT\\n1:\\nvzeroupper\\nret\\n");\n'),
        # a function of the program itself with the name that mold gives the
        # table's entry for abort(), which the program calls too
        "a function named like an entry": (
            '__asm__(".weak abort\\n.text\\n.globl w8_calls_it\\nw8_calls_it:\\nvaddps %ymm0, %ymm0, %ymm0\\n"\n'
            '        "call abort$plt\\nvzeroupper\\nret\\n.globl base_aborts\\nbase_aborts:\\ncall abort@PLT\\n"\n'
            '        "abort$plt:\\naddps %xmm0, %xmm0\\nret\\n");\n'),
        # 8-lane functions in sections of their own: w8_far_mid returns dirty
        # through a tail jump, to 8-lane code that cleans up
        "sections": ('__asm__(".text\\n.globl w8_far\\nw8_far:\\ncall w8_far_mid\\nvzeroupper\\nret\\n"\n'
                     '        ".section .text.far,\\"ax\\",@progbits\\nnop\\nw8_far_mid:\\njmp w8_far_end\\n"\n'
                     '        "w8_far_end:\\nvaddps %ymm0, %ymm0, %ymm0\\nret\\n.text\\n");\n'),
        "data with another record": record % "baseline,fma=off",
        "data with a malformed record": record % "baseline,fma=of",
    }

    def compile_(name, form, *flags):
        src, obj = os.path.join(d, name + ".c"), os.path.join(d, f"{name} {form}.o")
        with open(src, "w") as fh:
            fh.write(sources[name])
        r = subprocess.run([*cc, *cc_args, "-O2", "-fPIC", *flags, "-c", src, "-o", obj], capture_output=True, text=True)
        return obj if r.returncode == 0 else None

    def program(name, *objects):
        path = os.path.join(d, name)
        subprocess.run([*cc, *cc_args, "-shared", "-nostdlib", "-fno-lto", *objects, "-o", path], check=True)
        return path

    def archive(*objects):
        return write_archive(os.path.join(d, f"lib{len(os.listdir(d))}.a"), objects)

    def holds_data(obj):
        # (not by holds_lto(), which the cases test)
        with open(obj, "rb") as fh:
            contents = fh.read()
        return contents[:4] == b"BC\xc0\xde" or b".gnu.lto_" in contents or b".llvm.lto" in contents
    plain = {name: compile_(name, "ordinary", "-fno-lto") for name in sources}
    slim, slim_above = (compile_(name, "slim", "-flto", "-fno-fat-lto-objects") for name in ("library", "above baseline"))
    if slim and (not holds_data(slim) or (object_kind(slim) != "bitcode" and has_code(objdump, slim))):
        slim = None
    good = program("good.so", plain["library"])
    finding = program("finding.so", plain["library"], plain["a finding"])
    norecord = program("norecord.so", plain["no record"])
    noentries = program("noentries.so", plain["no entries"])
    above = program("above.so", plain["above baseline"])
    nothing = os.path.join(d, "none")
    missing = "required functions not audited: pffft_new_setup, pffft_transform"
    lib = archive(plain["library"])
    cases = [
        # without it, the archive alone as ever: the program is not read
        ("ordinary objects, a program with a finding", finding, lib, 0, None),
        ("ordinary objects, no program", nothing, lib, 0, None),
    ]
    if slim:
        cases += [
            # with it, the program on its own: its functions, record and entries
            ("no machine code", good, archive(slim), 0, "good.so: OK"),
            ("no machine code, a program with a finding", finding, archive(slim), 1, "isa: base_avx"),
            ("no machine code, a program that calls the stack protector",
             program("protector.so", plain["library"], plain["stack protector"]), archive(slim), 0, "protector.so: OK"),
            ("no machine code, a program with a function named like an entry",
             program("named.so", plain["library"], plain["a function named like an entry"]), archive(slim), 1,
             "transition: w8_calls_it"),
            ("no machine code, a program that keeps its relocations",
             program("relocs.so", plain["library"], plain["sections"], "-Wl,--emit-relocs"), archive(slim), 0,
             "relocs.so: OK"),
            ("no machine code, a program without the record", norecord, archive(slim), 1, "no ISA marker"),
            ("no machine code, a program without the entries", noentries, archive(slim), 1, missing),
            ("no machine code and a program above baseline", above, archive(slim_above), 77, "audit skipped"),
            ("no machine code, no program", nothing, archive(slim), 1, nothing),
            ("no machine code, an object for the program", plain["library"], archive(slim), 1, "not a linked program"),
            ("no machine code, an archive with programs for the program", archive(good, plain["library"]), archive(slim), 1,
             "not a linked program"),
            # and every other member of the archive: its code and its records
            ("a member with machine code", good, archive(slim, plain["no entries"]), 0, "good.so: OK"),
            ("a member with the record, a program without it", norecord, archive(slim, plain["no entries"]), 1,
             "no ISA marker"),
            ("a member with a finding", good, archive(slim, plain["a finding"]), 1, "isa: base_avx"),
            ("a member of data", good, archive(slim, plain["data"]), 0, "good.so: OK"),
            ("a member of data with another record", good, archive(slim, plain["data with another record"]), 1,
             "conflicting ISA records"),
            ("a member of data with a malformed record", good, archive(slim, plain["data with a malformed record"]), 1,
             "a malformed ISA record"),
        ]
    else:
        print("skip link-time optimization objects without machine code (the compiler writes none)")
    if slim and plain["a finding in a section"]:   # (GCC does not quote the name)
        cases.append(("a member with a finding, in a section whose name has a blank", good,
                      archive(slim, plain["a finding in a section"]), 1, "isa: base_avx"))
    fat = {name: compile_(name, "fat", "-flto", "-ffat-lto-objects")
           for name in ("library", "library with a finding", "no record", "no entries", "above baseline")}
    if all(obj and object_kind(obj) != "bitcode" and holds_data(obj) and has_code(objdump, obj) for obj in fat.values()):
        f = archive(fat["library"])
        cases += [
            ("machine code too", good, f, 0, "good.so: OK"),
            ("machine code too, a program with a finding", finding, f, 1, "isa: base_avx"),
            ("machine code with a finding", good, archive(fat["library with a finding"]), 1, "isa: base_avx"),
            ("machine code without the entries", good, archive(fat["no entries"]), 1, missing),
            ("machine code without the record", good, archive(fat["no record"]), 1, "no ISA marker"),
            ("machine code too, a program without the entries", noentries, f, 1, missing),
            ("machine code too, a program without the record", norecord, f, 1, "no ISA marker"),
            ("machine code too, a program above baseline", above, f, 1, "conflicting ISA records"),
            # the archive's record alone does not skip the audit
            ("machine code above baseline, a program without the record", norecord, archive(fat["above baseline"]), 1,
             "no ISA marker"),
            ("machine code and a program above baseline", above, archive(fat["above baseline"]), 77, "audit skipped"),
            ("machine code too, the archive for the program", f, f, 1, "not a linked program"),
        ]
        if slim:
            cases.append(("one member with machine code, one without", good,
                          archive(fat["library with a finding"], slim), 1, "isa: base_avx"))
    else:
        print("skip link-time optimization objects with machine code (the compiler writes none)")
    runs = [(name, ["--require", "pffft_new_setup,pffft_transform", "--lto-image", image, file_], want, reason)
            for name, image, file_, want, reason in cases]
    return audit_runs(objdump, runs, "link-time optimization")


# the ISA record of the self-tests' library objects
FIXTURE_ISA = "pffft-isa-x86-64:baseline,fma=on"


def self_test_map_images(objdump, cc, cc_args, linker, tmp):
    """the image audit of DLLs linked from a test object and libraries of
    several names, by their maps: with and without link-time code
    generation, the library's entries are found (its name may hold spaces
    and start like a map flag), another library's member of the same
    object name is not audited, and a library name that selects only the
    test's code fails on the missing entries"""
    status = 0
    texts = {
        "pffft": ".text\n.globl pffft_new_setup\npffft_new_setup:\nret\n.globl pffft_transform\npffft_transform:\n"
                 f'ret\n.section .rdata,"dr"\n.asciz "{FIXTURE_ISA}"\n',
        # another library's member named pffft.obj too, with code outside
        # the contract
        "helper": ".text\n.globl helper_avx\nhelper_avx:\nvaddps %ymm1, %ymm2, %ymm0\nvzeroupper\nret\n",
        "test": ".text\n.globl test_main\ntest_main:\nret\n",
    }
    obj = {}
    for name, text in texts.items():
        d = os.path.join(tmp, "images", name)
        os.makedirs(d, exist_ok=True)
        src, obj[name] = os.path.join(d, "fixture.S"), os.path.join(d, "test.obj" if name == "test" else "pffft.obj")
        with open(src, "w") as fh:
            fh.write(text)
        subprocess.run([*cc, *cc_args, "-c", src, "-o", obj[name]], check=True)
    il = os.path.join(tmp, "images", "il.obj")
    with open(il, "wb") as fh:
        fh.write(b"\x00\x00\xff\xff\x01\x00\x64\x86" + bytes(4) + IL_MAGIC + bytes(64))
    helper_lib = os.path.join(tmp, "images", "helper lib.lib")
    subprocess.run([linker, "/lib", "/nologo", f"/out:{helper_lib}", obj["helper"]], check=True, capture_output=True)
    runs = []
    for k, library in enumerate(("pffft", "i pffft", "f pffft", "pffft dbg", " pffft", "pffft_static", "pffft-x64")):
        lib = os.path.join(tmp, "images", library + ".lib")
        subprocess.run([linker, "/lib", "/nologo", f"/out:{lib}", obj["pffft"]], check=True, capture_output=True)
        dll, mp = os.path.join(tmp, "images", f"image{k}.dll"), os.path.join(tmp, "images", f"image{k}.map")
        subprocess.run([linker, "/nologo", "/dll", "/noentry", "/nodefaultlib", "/opt:noref", "/opt:noicf",
                        "/include:pffft_new_setup", "/include:pffft_transform", "/include:helper_avx",
                        f"/map:{mp}", f"/out:{dll}", obj["test"], lib, helper_lib], check=True, capture_output=True)
        for mode, ltcg in (("without LTCG", obj["pffft"]), ("LTCG", il)):
            base = ["--map", mp, "--require", "pffft_new_setup,pffft_transform", "--ltcg-objects", ltcg]
            runs.append((f"{library!r}, {mode}", [*base, "--map-library", library + ".lib", dll], 0, None))
            runs.append((f"{library!r}, {mode}, another library's name", [*base, "--map-library", "other.lib", dll], 1,
                         "required functions not audited: pffft_new_setup, pffft_transform"))
    # a member of the library's objects (--ltcg-objects) with a malformed
    # record fails the linked image's audit too
    bad = os.path.join(tmp, "images", "bad.obj")
    with open(os.path.join(tmp, "images", "bad.S"), "w") as fh:
        fh.write(f'.section .rdata,"dr"\n.asciz "{FIXTURE_ISA}"\n.asciz "pffft-isa-x86-64:baseline,fma=of"\n')
    subprocess.run([*cc, *cc_args, "-c", os.path.join(tmp, "images", "bad.S"), "-o", bad], check=True)
    image0 = (os.path.join(tmp, "images", "image0.dll"), os.path.join(tmp, "images", "image0.map"))
    runs.append(("a malformed record in an LTCG member", ["--map", image0[1], "--require", "pffft_new_setup,pffft_transform",
                 "--ltcg-objects", f"{il};{bad}", "--map-library", "pffft.lib", image0[0]], 1, "a malformed ISA record"))
    # the library's entries in an object of their own, and a library whose
    # name starts with a blank holding code outside the contract: its
    # function is audited, and found, under its name
    spaced = os.path.join(tmp, "images", " helper.lib")
    subprocess.run([linker, "/lib", "/nologo", f"/out:{spaced}", obj["helper"]], check=True, capture_output=True)
    dll, mp = os.path.join(tmp, "images", "spaced.dll"), os.path.join(tmp, "images", "spaced.map")
    subprocess.run([linker, "/nologo", "/dll", "/noentry", "/nodefaultlib", "/opt:noref", "/opt:noicf",
                    "/include:helper_avx", f"/map:{mp}", f"/out:{dll}", obj["pffft"], spaced],
                   check=True, capture_output=True)
    runs.append(("' helper', LTCG: its function's finding", ["--map", mp, "--require", "pffft_new_setup,pffft_transform",
                 "--ltcg-objects", il, "--map-library", " helper.lib", dll], 1, "helper_avx"))
    return status | audit_runs(objdump, runs, "linked image")


def self_test_fma(objdump, cc, cc_args, tmp):
    """FMA permission from the records the files hold: the library's ISA
    record (its fma part) and MSVC's 8-lane object (--wide-object); an
    8-lane function with FMA passes only where both allow it"""
    fma_code = ".text\n.globl w8_fma\nw8_fma:\nvfmadd231ps %ymm1, %ymm2, %ymm0\nvzeroupper\nret\n"
    base_code = ".text\n.globl base_fn\nbase_fn:\nret\n"

    def record(text):
        return f'.section .rodata\n.asciz "{text}"\n'
    texts = {
        "on": fma_code + record("pffft-isa-x86-64:baseline,fma=on"),
        "off": fma_code + record("pffft-isa-x86-64:baseline,fma=off"),
        "incomplete": fma_code + record("pffft-isa-x86-64:baseline"),
        "other off": base_code + record("pffft-isa-x86-64:baseline,fma=off"),
        "library": base_code + record("pffft-isa-x86-64:baseline,fma=on"),
        "wide off": fma_code + record("pffft-w8-object:fma=off"),
        "wide on": fma_code + record("pffft-w8-object:fma=on"),
        "wide unmarked": fma_code,
        # records that cannot be trusted: malformed next to a valid one,
        # incomplete or conflicting where the class alone would skip, an
        # 8-lane object of data with more than its one record
        "malformed": fma_code + record("pffft-isa-x86-64:baseline,fma=on") + record("pffft-isa-x86-64:baseline,fma=of"),
        "wide malformed": fma_code + record("pffft-w8-object:fma=on") + record("pffft-w8-object:fma=of"),
        "v3 malformed": base_code + record("pffft-isa-x86-64:baseline,fma=on") + record("pffft-v3-copy:usd"),
        "above incomplete": base_code + record("pffft-isa-x86-64:above-baseline"),
        "above conflicting": base_code + record("pffft-isa-x86-64:above-baseline,fma=on")
        + record("pffft-isa-x86-64:above-baseline,fma=off"),
        "above": base_code + record("pffft-isa-x86-64:above-baseline,fma=on"),
        "above off": base_code + record("pffft-isa-x86-64:above-baseline,fma=off"),
        "code only": base_code,
        "wide on with a record": fma_code + record("pffft-w8-object:fma=on") + record("pffft-isa-x86-64:baseline,fma=on"),
        "disabled, malformed ISA record": record("pffft-w8-object:disabled") + record("pffft-isa-x86-64:baseline,fma=of"),
        "wide data fma=off": record("pffft-w8-object:fma=off"),
        "disabled conflicting": record("pffft-w8-object:disabled") + record("pffft-w8-object:fma=on")
        + record("pffft-w8-object:fma=off") + record("pffft-isa-x86-64:baseline,fma=on"),
        "disabled with fma=on": record("pffft-w8-object:disabled") + record("pffft-w8-object:fma=on")
        + record("pffft-isa-x86-64:baseline,fma=on"),
    }
    obj = {}
    for k, (name, text) in enumerate(texts.items()):
        src, obj[name] = os.path.join(tmp, f"fma{k}.S"), os.path.join(tmp, f"fma{k}.obj")
        with open(src, "w") as fh:
            fh.write(text)
        subprocess.run([*cc, *cc_args, "-c", src, "-o", obj[name]], check=True)
    bitcode = os.path.join(tmp, "fma_bitcode.obj")
    with open(bitcode, "wb") as fh:
        fh.write(b"BC\xc0\xde" + bytes(60))
    finding = "fma in the 8-lane backend"
    il = ["--skip-empty", "--all-il-ok"]
    runs = (
        ("fma=on", [obj["on"]], 0, None),
        ("fma=off", [obj["off"]], 1, finding),
        ("fma=on with --no-fma", ["--no-fma", obj["on"]], 1, finding),
        ("a record without its fma part", [obj["incomplete"]], 1, "incomplete"),
        ("conflicting records", [obj["on"], obj["other off"]], 1, "conflicting ISA records"),
        ("the 8-lane object's fma=off", ["--wide-object", obj["wide off"], obj["other off"], obj["wide off"]], 1,
         finding),
        ("the 8-lane object's fma=off against the library's fma=on",
         ["--wide-object", obj["wide off"], obj["library"], obj["wide off"]], 1, "conflicting FMA records"),
        ("the 8-lane object's fma=on", ["--wide-object", obj["wide on"], obj["library"], obj["wide on"]], 0, None),
        ("an 8-lane object with code and no record",
         ["--wide-object", obj["wide unmarked"], obj["library"], obj["wide unmarked"]], 1, "holds no FMA record"),
        ("LTCG: the 8-lane object's fma=off, no library record",
         [*il, "--wide-object", obj["wide off"], bitcode, obj["wide off"]], 1, finding),
        ("LTCG: the 8-lane object's fma=on, no library record",
         [*il, "--wide-object", obj["wide on"], bitcode, obj["wide on"]], 0, None),
        ("a malformed ISA record next to a valid one", [obj["malformed"]], 1, "a malformed ISA record"),
        ("a malformed 8-lane object record next to a valid one",
         ["--wide-object", obj["wide malformed"], obj["library"], obj["wide malformed"]], 1, "a malformed record"),
        ("a malformed copy record", [obj["v3 malformed"]], 1, "a malformed record"),
        ("above baseline, incomplete: no skip", [obj["above incomplete"]], 1, "incomplete"),
        ("above baseline, conflicting: no skip", [obj["above conflicting"]], 1, "conflicting ISA records"),
        ("above baseline", [obj["above"]], 77, None),
        ("a data-only 8-lane object with conflicting records",
         [*il, "--wide-object", obj["disabled conflicting"], bitcode, obj["disabled conflicting"]], 1,
         "conflicting records of the 8-lane object"),
        ("the same object for the image's entries",
         ["--require-if-wide", "w8_fma", "--wide-object", obj["disabled conflicting"], obj["library"]], 1,
         "conflicting records of the 8-lane object"),
        ("a data-only 8-lane object, disabled and fma=on",
         [*il, "--wide-object", obj["disabled with fma=on"], bitcode, obj["disabled with fma=on"]], 1,
         "conflicting records of the 8-lane object"),
        ("--expect-marker of conflicting records", ["--expect-marker", "fma=on", obj["on"], obj["other off"]], 1,
         "conflicting ISA records"),
        ("--expect-marker of a malformed record", ["--expect-marker", "baseline", obj["malformed"]], 1,
         "a malformed ISA record"),
        # the library's and the 8-lane object's FMA records disagree: no
        # skip, no expected marker, either way round
        ("above baseline fma=on, the 8-lane object's fma=off",
         ["--wide-object", obj["wide off"], obj["above"], obj["wide off"]], 1, "conflicting FMA records"),
        ("above baseline fma=off, the 8-lane object's fma=on",
         ["--wide-object", obj["wide on"], obj["above off"], obj["wide on"]], 1, "conflicting FMA records"),
        ("--expect-marker fma=on, the 8-lane object's fma=off",
         ["--expect-marker", "fma=on", "--wide-object", obj["wide off"], obj["above"]], 1, "conflicting FMA records"),
        ("--expect-marker fma=off, the 8-lane object's fma=on",
         ["--expect-marker", "fma=off", "--wide-object", obj["wide on"], obj["above off"]], 1,
         "conflicting FMA records"),
        # an object given apart from the files: its records are checked, and
        # it never supplies the files' ISA record
        ("the disabled object's malformed ISA record",
         ["--require-if-wide", "pffft_w8_new_setup,pffft_w8_transform", "--wide-object",
          obj["disabled, malformed ISA record"], obj["library"]], 1, "a malformed ISA record"),
        ("an ISA record in the 8-lane object only",
         ["--wide-object", obj["wide on with a record"], obj["code only"]], 1, "no ISA marker"),
        # an 8-lane object without code holds "disabled" only, even where the
        # files' record would skip the audit
        ("above baseline, an 8-lane object of data with fma=off",
         ["--wide-object", obj["wide data fma=off"], obj["above"]], 1, "without code holds an FMA record"),
        ("--expect-marker, an 8-lane object of data with fma=off",
         ["--expect-marker", "fma=on", "--wide-object", obj["wide data fma=off"], obj["above"]], 1,
         "without code holds an FMA record"),
        # the library's objects of --ltcg-objects: their records are checked,
        # and never stand in for the files' ISA record
        ("a malformed record in an --ltcg-objects object", ["--ltcg-objects", obj["malformed"], obj["library"]], 1,
         "a malformed ISA record"),
        ("an ISA record in --ltcg-objects only", ["--ltcg-objects", obj["library"], obj["code only"]], 1,
         "no ISA marker"),
        ("--expect-marker without a disassembler",
         ["--objdump", os.path.join(tmp, "no-objdump"), "--expect-marker", "fma=on", obj["on"]], 0, None),
        ("--expect-marker fma=off", ["--expect-marker", "fma=off", obj["off"]], 0, None),
        ("--expect-marker baseline,fma=off", ["--expect-marker", "baseline,fma=off", obj["off"]], 0, None),
        ("--expect-marker fma=on of fma=off", ["--expect-marker", "fma=on", obj["off"]], 1, None),
        ("--expect-marker baseline of fma=off", ["--expect-marker", "baseline", obj["off"]], 0, None),
    )
    return audit_runs(objdump, runs, "FMA record")


def self_test_map_library():
    """--map-library: the library's members (by its name as text, case
    ignored: names with spaces and regex characters too) and objects outside
    a library; not other libraries' members or the linker's entries"""
    status = 0
    cases = (
        ("pffft", {"pffft:pffft.obj": True, "PFFFT:pffft_common.obj": True, "test_pffft_wide.obj": True,
                   "other:pffft.obj": False, "<linker-defined>": False, "pffftXdbg:pffft.obj": False}),
        ("pffft+dbg", {"pffft+dbg:pffft.obj": True, "pffft:pffft.obj": False, "pffftdbg:pffft.obj": False}),
        ("pffft.dbg", {"pffft.dbg:pffft.obj": True, "pffftXdbg:pffft.obj": False}),
        ("pffft dbg", {"pffft dbg:pffft.obj": True, "pffft:pffft.obj": False, "test dbg.obj": True}),
    )
    for library, objects in cases:
        selected = library_objects(library)
        bad = [o for o, want in objects.items() if selected(o) != want]
        if bad:
            print(f"FAIL --map-library {library!r}: wrong selection of {bad}"); status = 1
        else:
            print(f"ok   --map-library {library!r}")
    # a map line whose Lib:Object holds a space
    with tempfile.TemporaryDirectory() as tmp:
        mp = os.path.join(tmp, "spaces.map")
        with open(mp, "w") as fh:
            fh.write(" 0001:00000000       pffft_new_setup            0000000180001000 f   pffft dbg:pffft.obj\n"
                     " 0001:00000010       helper                     0000000180001010 f   test.obj\n"
                     " 0001:00000020       other_fn                   0000000180001020 f   other lib:x.obj\n")
        mapped, _ = msvc_map(mp, library_objects("pffft dbg"))
        got = {names[0]: sel for _, names, sel in mapped}
        if got != {"pffft_new_setup": True, "helper": True, "other_fn": False}:
            print(f"FAIL map objects with spaces: {got}"); status = 1
        else:
            print("ok   map objects with spaces")
    return status


def self_test_report():
    """report() prints every finding"""
    f, out = Function(("x", 1), ".text", "base_fn", 0), io.StringIO()
    with contextlib.redirect_stdout(out):
        report("x", 1, [("isa", f, Insn(k, [0x90], "nop"), f"finding {k}") for k in range(100)])
    if out.getvalue().splitlines()[1:] != [f"  isa: base_fn+{k:#x}: finding {k}: nop" for k in range(100)]:
        print("FAIL report: 100 findings, not all of them printed")
        return 1
    print("ok   report: every finding printed")
    return 0


def self_test_same_names(objdump, cc, cc_args, allowed, tmp, elf):
    """an archive with two members of one name (as a CMake unity build makes
    them: every target's object is unity_0_c.c.o), one whose name starts
    with a space, and one named as a numbered name of theirs could be: a
    baseline function at offset 0 of each but the second, which has an
    8-lane one there; each keeps its own name and instructions. Only for
    ELF targets ('elf': the format of the fixtures' objects), with the
    binutils ar next to objdump (or on the PATH)."""
    # the ar of objdump's binutils (x86_64-w64-mingw32-objdump: ...-ar), where
    # its name says so, else the one on the PATH
    sibling = os.path.basename(objdump).replace("objdump", "ar")
    ar = os.path.join(os.path.dirname(objdump), sibling) if sibling != os.path.basename(objdump) else None
    if not ar or not os.path.isfile(ar):
        ar = shutil.which("ar")
    if not elf or not ar:
        print("skip archive members of one name (no ar, or not ELF)")
        return 0
    members = (("one", "unity_0_c.c.o", "base_fn", "movaps %xmm1, %xmm0"),
               ("two", "unity_0_c.c.o", "w8_fn", "vaddps %ymm1, %ymm2, %ymm0\nvzeroupper"),
               ("four", " foo.o", "base3_fn", "movaps %xmm3, %xmm0"),
               ("three", "unity_0_c.c.o#2", "base2_fn", "movaps %xmm2, %xmm0"))
    objs = []
    for d, member, fn, code in members:
        os.makedirs(os.path.join(tmp, d))
        src, obj = os.path.join(tmp, d, "unity.S"), os.path.join(tmp, d, member)
        with open(src, "w") as fh:
            fh.write(f".text\n.globl {fn}\n.type {fn},@function\n{fn}:\n{code}\nret\n")
        subprocess.run([*cc, *cc_args, "-c", src, "-o", obj], check=True)
        objs.append(obj)
    lib = os.path.join(tmp, "same_names.a")
    subprocess.run([ar, "qc", lib, *objs], check=True, env=TOOL_ENV)          # q: all members kept
    return compare("archive members of one name", [], check_file(objdump, lib, allowed),
                   ["base_fn", "w8_fn", "base3_fn", "base2_fn"])


def main():
    with tempfile.TemporaryDirectory() as tmp:
        return audit(sys.argv[1:], tmp)


def audit(args, tmp):
    objdump, fma, cc, cc_args, selftest, files = "objdump", True, None, [], False, []
    transitions_ = True
    wide_tu = False
    skip_empty = False
    map_file, map_objects, required = None, ".", []
    required_unless_ltcg, ltcg_objects, all_il_ok, linker = [], [], False, None
    required_if_v3, v3_objects = [], []
    required_if_wide, wide_objects = [], []
    require_wide = False
    lto_image = None
    expect_marker = None
    header = CPU_HEADER
    while args:
        a = args.pop(0)
        if a == "--objdump":
            objdump = args.pop(0)
        elif a == "--no-fma":
            fma = False
        elif a == "--no-transitions":
            transitions_ = False
        elif a == "--wide-tu":
            wide_tu = True
        elif a == "--skip-empty":
            skip_empty = True
        elif a == "--map":
            map_file = args.pop(0)
        elif a == "--map-objects":
            map_objects = args.pop(0)
        elif a == "--require":
            required = [x for x in args.pop(0).split(",") if x]
        elif a == "--require-unless-ltcg":
            required_unless_ltcg = [x for x in args.pop(0).split(",") if x]
        elif a == "--ltcg-objects":
            ltcg_objects = [x for x in args.pop(0).split(";") if x]
        elif a == "--require-if-v3":
            required_if_v3 = [x for x in args.pop(0).split(",") if x]
        elif a == "--v3-object":
            v3_objects += [x for x in args.pop(0).split(";") if x]
        elif a == "--require-if-wide":
            required_if_wide = [x for x in args.pop(0).split(",") if x]
        elif a == "--wide-object":
            wide_objects += [x for x in args.pop(0).split(";") if x]
        elif a == "--map-library":
            # the library's file name: the map names it without its last
            # extension (pffft_static.lib: pffft_static)
            map_objects = library_objects(os.path.splitext(args.pop(0))[0])
        elif a == "--require-wide":
            require_wide = True
        elif a == "--lto-image":
            lto_image = args.pop(0)
            if lto_image[:1] == "@":
                with open(lto_image[1:], "rb") as fh:
                    lto_image = os.fsdecode(fh.read().rstrip(b"\r\n"))
        elif a == "--all-il-ok":
            all_il_ok = True
        elif a == "--linker":
            linker = args.pop(0)
        elif a == "--header":
            header = args.pop(0)
        elif a == "--expect-marker":
            expect_marker = args.pop(0)
        elif a == "--self-test":
            selftest = True
        elif a == "--cc":
            cc = [args.pop(0)]
        elif a == "--cc-arg":
            cc_args.append(args.pop(0))
        else:
            # CMake passes $<TARGET_OBJECTS:...> as one ;-separated argument
            files.extend(x for x in a.split(";") if x)
    allowed = wide_features(header, fma, wide_tu)
    # --expect-marker reads the files' bytes only (objdump: for --wide-object)
    if not expect_marker or wide_objects:
        version = run(objdump, "--version").splitlines()
        if not version or "GNU objdump" not in version[0]:
            # llvm-objdump formats instructions and relocations differently
            print(f"{objdump}: not GNU objdump ({version[0] if version else 'no version'})")
            return 2
    if selftest:
        if not cc:
            print(__doc__); return 2
        return self_test(objdump, cc, cc_args, allowed, linker)
    if not files or (required_if_wide and not wide_objects):
        print(__doc__); return 2
    # the files that each stand for the whole library, with its ISA record
    # and the required functions (None: the files do, together); the records
    # are checked in all of the library's files, whatever is audited of them
    library, whole = files, None
    inputs = lto_inputs(objdump, files, lto_image, tmp) if lto_image else None
    if inputs:
        files, whole = inputs
        flags = objdump_header(objdump, lto_image)[1]
        if object_kind(lto_image) == "archive" or not flags & {"EXEC_P", "DYNAMIC"}:
            print(f"{lto_image}: not a linked program")
            return 1
    # every record checked before any decision is taken from one (a skip, a
    # requirement dropped, the FMA rule)
    problem = records_problem(objdump, files, wide_objects, v3_objects, library + ltcg_objects)
    if problem:
        print(problem)
        return 1
    if expect_marker:
        records = isa_records(files)
        if "," in expect_marker:
            markers = {f"{cls},fma={f}" if f else cls for cls, f in records}
        elif expect_marker.startswith("fma="):
            markers = {f"fma={f}" for _, f in records}
        else:
            markers = {cls for cls, _ in records}
        print(f"ISA markers: {', '.join(sorted(markers)) or 'none'} (expected {expect_marker})")
        return 0 if markers == {expect_marker} else 1
    if required_if_v3 and holds(files, V3_USED_MARKER):
        # the entries of the 4-lane FMA copy, where pffft.c says it uses it
        required = required + required_if_v3
    if required_if_wide:
        # the 8-lane entries, unless MSVC's 8-lane object says it compiled no
        # backend (and has no code)
        disabled = [p for p in wide_objects if wide_object_disabled(objdump, p)]
        if len(disabled) == len(wide_objects):
            print(f"the 8-lane object compiled no backend ({os.path.basename(disabled[0])}): "
                  f"not required: {', '.join(required_if_wide)}")
        else:
            required = required + required_if_wide
    ltcg = [p for p in ltcg_objects if object_kind(p) in ("il", "bitcode")]
    if required_unless_ltcg:
        if ltcg:
            print(f"link-time code generation ({os.path.basename(ltcg[0])}): "
                  f"not required: {', '.join(required_unless_ltcg)}")
        else:
            required = required + required_unless_ltcg
    if map_file and ltcg_objects and not ltcg:
        # without link-time code generation the library's code is only in its
        # own objects: audit those (other objects, such as the test's, are
        # not compiled for this contract)
        own = {os.path.basename(p).lower() for p in ltcg_objects}
        chosen = map_objects  # --map-objects or --map-library: both must hold

        def map_objects(obj, own=own, chosen=chosen):
            if obj.split(":")[-1].lower() not in own:
                return False
            return chosen(obj) if callable(chosen) else re.search(chosen, obj) is not None
        print("no link-time code generation: auditing the functions of " + ", ".join(sorted(own)))
    marked = [marker_status(isa_markers(group), any(object_kind(p) in ("il", "bitcode") for p in group),
                            os.environ.get("PFFFT_REQUIRE_ISA_AUDIT") == "1")
              for group in ([files] if whole is None else [[p] for p in whole])]
    if 1 in marked:
        return 1
    if 77 in marked:
        return 77
    allowed_fma = fma_permission(files, wide_objects, objdump)[0]  # (records_problem() checked them)
    if fma and not allowed_fma:
        print("the library's FMA record says fma=off: FMA is rejected in the 8-lane backend")
    allowed = wide_features(header, fma and allowed_fma, wide_tu)
    status, checked_any, skipped, data_only = 0, False, 0, 0
    for path in files:
        kind = object_kind(path)
        if skip_empty and kind in ("il", "bitcode"):
            print(f"{path}: {'MSVC /GL object' if kind == 'il' else 'LLVM bitcode'} (no machine code), skipped")
            skipped += 1
            continue
        if path in v3_objects and v3_object_without_copy(objdump, path):
            print(f"{path}: the 4-lane FMA object without the copy (data only), skipped")
            data_only += 1
            continue
        if path in wide_objects and wide_object_disabled(objdump, path):
            print(f"{path}: the 8-lane object without the backend (data only), skipped")
            data_only += 1
            continue
        checked, findings, names = check_file(objdump, path, allowed, transitions_, map_file, map_objects)
        if required and (whole is None or path in whole):
            missing = [r for r in required if r not in names]
            if missing:
                print(f"{path}: required functions not audited: {', '.join(missing)}")
                status = 1
        if require_wide and (whole is None or path in whole) and not any(w8(n) for n in names):
            print(f"{path}: no 8-lane function audited")
            status = 1
        checked_any = checked_any or checked > 0
        status |= report(path, checked, findings)
    if not checked_any:
        # (an object without machine code at least, besides the copy's
        # object of a build without the copy and the 8-lane object of a build
        # without the backend)
        if all_il_ok and skipped > 0 and skipped + data_only == len(files):
            print("no object holds machine code (link-time code generation): the linked image is audited")
        else:
            print("no file held machine code")
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
