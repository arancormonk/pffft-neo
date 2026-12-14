#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""Check the functions of the 4-lane FMA object (src/pffft_v3_tu.c). The
ISA audit (check_isa_baseline.py) admits AVX2 and FMA only in functions
named pffft_v3_*, so a helper of the shared headers that a compiler emits
out of line under another name (always-inline code under
-finstrument-functions, say) would fail it, and would run code the CPU may
not have. An object with the copy (its marker, "pffft-v3-copy:built")
defines its entries, pffft_v3_transform and pffft_v3_transform_ordered,
and only functions named pffft_v3_*, also where pffft.c does not use it
(its baseline code fused); one without it (PFFFT_DISABLE_V3 or
PFFFT_DISABLE_FMA among the library's definitions) defines no function.
The compilers' instrumentation functions may be in either: GCC's
constructors and destructors (--coverage, -fprofile-generate:
_sub_I_00100_0, _sub_D_00100_1) and Clang's coverage and profile
functions (--coverage: __llvm_gcov_init, __llvm_gcov_reset,
__llvm_gcov_writeout; __llvm_profile_*). They are not pffft_v3_*, so the
audit holds them to baseline x86-64.

An object with the copy also carries the marker of its [re | im] kernels
(src/pffft_v3_tu.c): "pffft-v3-ri:6" (radix 4, 8 and 6), "pffft-v3-ri:4"
(radix 4 alone, without the terminal radix-8 merge) or "pffft-v3-ri:0"
(none: a threshold no pass reaches, which lets the compiler drop them).
Each kernel it names must be a defined function symbol (GCC's clone
suffixes allowed) one of which itself computes on 256-bit registers (a VEX
add, subtract, multiply or multiply-add on ymm registers, not just a move),
and each interleaving one (_ol) must interleave 32-bit elements across the
halves: vpermps, or vunpcklps/vunpckhps on ymm registers (which work within
each half) together with a permute, insert or extract whose immediate moves
data between the halves. A function's instructions are those within its
symbol's address range, whatever labels lie in between. Limit: an object
with two code sections of the same name (-ffunction-sections
-fno-unique-section-names) is rejected, not separated. This checks that
the kernels were emitted; that each stores what it should is for the tests
at run time.

--require-marker (or PFFFT_TEST_V3_UNUSED=1 in the environment, as the CI
jobs whose baseline code is fused set it) requires the copy: its marker,
and so its entries, in the object, which pffft.c does not reference there
(the copy is built and unused).

usage: check_v3_names.py [--objdump PATH] [--require-marker] OBJECT...   (ELF objects)
       check_v3_names.py --self-test --cc CC [--objdump PATH]
"""
import os
import re
import subprocess
import sys
import tempfile

PREFIX = "pffft_v3_"
ENTRIES = ("pffft_v3_transform", "pffft_v3_transform_ordered")
MARKER = b"pffft-v3-copy:built\0"
RI_MARKER = re.compile(rb"pffft-v3-ri:([046])\0")
# the kernels of each RI_MARKER tag, without the prefix
RI_KERNELS = {
    b"6": ("passf4_ri_ps", "passf4_ri_ol_ps", "passf8_ri_ps", "passf8_ri_ol_ps", "passf6_ri_ps", "passf6_ri_ol_ps"),
    b"4": ("passf4_ri_ps", "passf4_ri_ol_ps"),
    b"0": (),
}
# 256-bit arithmetic, and the 32-bit interleave of the _ol kernels across
# the halves: vpermps, or an unpack (which works within each 128-bit half)
# with an instruction whose immediate moves data from one half to the other
YMM_ARITH = re.compile(r"^v(add|sub|mul|fn?m(add|sub)[0-9]+)ps\b.*%ymm")
YMM_PERMPS = re.compile(r"^vpermps\b.*%ymm")
YMM_UNPACK = re.compile(r"^vunpck[lh]ps\b.*%ymm")
YMM_IMM = re.compile(r"^(vperm2[fi]128|vpermpd|vpermq|vinsert[fi]128|vextract[fi]128)\s+\$(0x[0-9a-f]+|[0-9]+),.*%ymm")


def crosses_halves(insn):
    """whether an instruction (AT&T syntax) moves data between the 128-bit
    halves of a ymm register by its immediate: vperm2f128/vperm2i128 where
    the low half takes a high half or the high half a low one (not zeroed),
    vpermpd/vpermq where an element of one half comes from the other,
    vinsertf128/vinserti128 into and vextractf128/vextracti128 from the
    high half"""
    m = YMM_IMM.match(insn)
    if not m:
        return False
    op, imm = m.group(1), int(m.group(2), 0)
    if op.startswith("vperm2"):
        low, high = imm & 3, (imm >> 4) & 3
        return (not imm & 0x08 and low in (1, 3)) or (not imm & 0x80 and high in (0, 2))
    if op in ("vpermpd", "vpermq"):
        return any(((imm >> (2 * i)) & 3) // 2 != i // 2 for i in range(4))
    return imm & 1 == 1
# the instrumentation functions of a unit: GCC's constructors and
# destructors, Clang's coverage and profile functions
COMPILER = re.compile(r"_sub_[ID]_[0-9]{5}_[0-9]+|__llvm_(gcov|profile)_[a-z0-9_]+")
# objdump's headers in the C locale, whatever the caller's (LANGUAGE, which
# overrides LC_ALL for messages in GNU gettext, unset), as check_isa_baseline
TOOL_ENV = {k: v for k, v in os.environ.items() if k != "LANGUAGE"}
TOOL_ENV["LC_ALL"] = "C"


def function_symbols(objdump, path):
    """the function symbols an ELF object defines: (name, section, start,
    size) each"""
    out = subprocess.run([objdump, "-t", "-w", path], check=True, stdout=subprocess.PIPE, text=True,
                         env=TOOL_ENV).stdout
    symbols = []
    for line in out.splitlines():
        # value, flags ("F": a function), section, size, the visibility
        # where it is not default (.hidden, .protected, .internal), name
        m = re.match(r"^([0-9a-f]{8,16})\s+(.*?)\s+(\S+)\s+([0-9a-f]+)\s+(?:\.(?:hidden|protected|internal)\s+)?(\S+)$",
                     line)
        if m and "F" in m.group(2).split() and m.group(3) != "*UND*":
            symbols.append((m.group(5), m.group(3), int(m.group(1), 16), int(m.group(4), 16)))
    return symbols


def function_names(objdump, path):
    """the function symbols an ELF object defines"""
    return [s[0] for s in function_symbols(objdump, path)]


def instructions(objdump, path):
    """the instructions of each function symbol of an ELF object, by name:
    those in its section within its address range (to the next function
    of the section where its size is 0), whatever labels the disassembly
    shows in between (local ones kept by -Wa,-L, say); None where two code
    sections have the same name, which the names cannot tell apart"""
    out = subprocess.run([objdump, "-d", "-w", "--no-show-raw-insn", path], check=True, stdout=subprocess.PIPE,
                         text=True, env=TOOL_ENV).stdout
    by_section, section = {}, None
    for line in out.splitlines():
        m = re.match(r"^Disassembly of section (\S+):$", line)
        if m:
            if m.group(1) in by_section:
                return None
            section = by_section.setdefault(m.group(1), [])
            continue
        m = re.match(r"^\s+([0-9a-f]+):\s+(.*)$", line)
        if m and section is not None:
            section.append((int(m.group(1), 16), m.group(2).strip()))
    symbols = function_symbols(objdump, path)
    funcs = {}
    for name, sec, start, size in symbols:
        end = start + size
        if size == 0:
            later = [s[2] for s in symbols if s[1] == sec and s[2] > start]
            end = min(later) if later else float("inf")
        funcs[name] = [i for a, i in by_section.get(sec, []) if start <= a < end]
    return funcs


def kernel_ok(insns, interleave):
    """whether one function's instructions are those of a kernel"""
    if not any(YMM_ARITH.search(i) for i in insns):
        return False
    if not interleave:
        return True
    return (any(YMM_PERMPS.search(i) for i in insns)
            or (any(YMM_UNPACK.search(i) for i in insns) and any(crosses_halves(i) for i in insns)))


def check_kernels(objdump, path, data, functions):
    """the [re | im] kernels the object's marker names, among its defined
    function symbols (`functions`): 0 if all are there, each a function
    (or a compiler's clone of it) that holds the instructions itself"""
    m = RI_MARKER.search(data)
    if not m:
        print(f"{path}: the 4-lane FMA copy without the marker of its [re | im] kernels")
        return 1
    status, funcs = 0, instructions(objdump, path)
    if funcs is None:
        print(f"{path}: code sections with the same name (-fno-unique-section-names?): not supported")
        return 1
    for kernel in RI_KERNELS[m.group(1)]:
        name = PREFIX + kernel
        found = [f for f in functions if re.fullmatch(re.escape(name) + r"(\.[A-Za-z_]+\.[0-9]+)*", f)]
        if not found:
            print(f"{path}: no [re | im] kernel function {name}")
            status = 1
            continue
        interleave = kernel.endswith("_ol_ps")
        if not any(kernel_ok(funcs.get(f, []), interleave) for f in found):
            print(f"{path}: no function {name} (or clone) does 256-bit arithmetic"
                  + (" and interleaves across the halves" if interleave else ""))
            status = 1
    if not status:
        print(f"{path}: [re | im] kernels {m.group(1).decode()}: {len(RI_KERNELS[m.group(1)])} found")
    return status


def check(objdump, files, require_marker=False):
    status = 0
    for path in files:
        with open(path, "rb") as fh:
            data = fh.read()
        copy = MARKER in data
        names = [n for n in function_names(objdump, path) if not COMPILER.fullmatch(n)]
        bad = sorted(n for n in names if not n.startswith(PREFIX))
        if not copy:
            if require_marker:
                print(f"{path}: no 4-lane FMA copy (no marker), but the copy is required")
                status = 1
            if names:
                print(f"{path}: no 4-lane FMA copy (no marker), but functions: {', '.join(sorted(names))}")
                status = 1
            else:
                print(f"{path}: no 4-lane FMA copy (no marker) and no function")
            continue
        missing = [e for e in ENTRIES if e not in names]
        if missing:
            print(f"{path}: the 4-lane FMA copy without its entries: {', '.join(missing)}")
            status = 1
        if bad:
            print(f"{path}: functions not named {PREFIX}*: {', '.join(bad)}")
            status = 1
        if not missing and not bad:
            print(f"{path}: the 4-lane FMA copy, {len(names)} functions, all named {PREFIX}*")
        status |= check_kernels(objdump, path, data, names)
    return status


# the [re | im] kernels of the self-test objects: a body for each (None:
# none), and the tag of their marker (None: no marker)
ARITH = "vaddps %ymm1,%ymm2,%ymm0\n\tvzeroupper"
IL = "vaddps %ymm1,%ymm2,%ymm0\n\tvpermps %ymm0,%ymm3,%ymm0\n\tvzeroupper"
KERNELS = {k: (IL if k.endswith("_ol_ps") else ARITH) for k in RI_KERNELS[b"6"]}
UNPACKS = "vaddps %ymm1,%ymm2,%ymm0\n\tvunpcklps %ymm1,%ymm0,%ymm2\n\tvunpckhps %ymm1,%ymm0,%ymm3"
# a local label after each kernel's first instruction, in front of the
# others, kept in the object by -Wa,-L: the disassembly shows it as a label
# of its own inside the function, as in a compiler's loop
LOCAL_LABELS = {k: f"nop\n.L_{k}_loop:\n\t{v}" for k, v in KERNELS.items()}
KERNEL_CASES = (
    # name, kernel bodies (name -> body), marker tag, expected status
    ("ri_all", KERNELS, "6", 0),
    ("ri_radix4", {k: KERNELS[k] for k in RI_KERNELS[b"4"]}, "4", 0),
    ("ri_none", {}, "0", 0),
    ("ri_no_marker", KERNELS, None, 1),
    ("ri_missing", {k: v for k, v in KERNELS.items() if k != "passf8_ri_ps"}, "6", 1),
    ("ri_radix4_missing", {"passf4_ri_ps": ARITH}, "4", 1),
    ("ri_moves_only", dict(KERNELS, passf6_ri_ps="vmovups %ymm1,%ymm0\n\tvzeroupper"), "6", 1),
    ("ri_ol_plain", dict(KERNELS, passf4_ri_ol_ps=ARITH), "6", 1),
    ("ri_ol_permpd", dict(KERNELS, passf8_ri_ol_ps="vaddps %ymm1,%ymm2,%ymm0\n\tvpermpd $0x4e,%ymm0,%ymm0"), "6", 1),
    ("ri_clone", dict({k: v for k, v in KERNELS.items() if k != "passf6_ri_ps"},
                      **{"passf6_ri_ps.constprop.0": ARITH}), "6", 0),
    ("ri_xmm_only", dict(KERNELS, passf8_ri_ps="vaddps %xmm1,%xmm2,%xmm0"), "6", 1),
    # an unpack works within each half: alone it does not interleave, with
    # a permute of the halves it does
    ("ri_ol_lone_unpack", dict(KERNELS, passf6_ri_ol_ps="vaddps %ymm1,%ymm2,%ymm0\n\tvunpcklps %ymm1,%ymm0,%ymm2"),
     "6", 1),
    ("ri_ol_unpack_fixup", dict(KERNELS, passf6_ri_ol_ps="vaddps %ymm1,%ymm2,%ymm0\n\tvunpcklps %ymm1,%ymm0,%ymm2"
                                "\n\tvunpckhps %ymm1,%ymm0,%ymm3\n\tvperm2f128 $0x20,%ymm3,%ymm2,%ymm0"), "6", 0),
    ("ri_ol_unpack_extract_high", dict(KERNELS, passf6_ri_ol_ps=UNPACKS + "\n\tvextractf128 $1,%ymm2,%xmm0"), "6", 0),
    # immediates that keep each half where it is: no fix-up
    ("ri_ol_unpack_extract_low", dict(KERNELS, passf6_ri_ol_ps=UNPACKS + "\n\tvextractf128 $0,%ymm2,%xmm0"), "6", 1),
    ("ri_ol_unpack_permpd_in_half", dict(KERNELS, passf8_ri_ol_ps=UNPACKS + "\n\tvpermpd $0xb1,%ymm2,%ymm0"), "6",
     1),
    ("ri_ol_unpack_perm2f128_same", dict(KERNELS, passf4_ri_ol_ps=UNPACKS + "\n\tvperm2f128 $0x30,%ymm3,%ymm2,%ymm0"),
     "6", 1),
    # the instructions must be in one function, not spread over a kernel
    # and its clone
    ("ri_ol_split_over_clone", dict({k: v for k, v in KERNELS.items() if k != "passf4_ri_ol_ps"},
                                    **{"passf4_ri_ol_ps": "vaddps %ymm1,%ymm2,%ymm0",
                                       "passf4_ri_ol_ps.constprop.0": "vpermps %ymm0,%ymm3,%ymm0"}), "6", 1),
)
# the kernels as plain labels of one function, not functions of their own
LABEL_CASES = (("ri_labels_only", 1),)
# assembled with -Wa,-L: name, kernel bodies, expected status
KEPT_LABEL_CASES = (
    ("ri_local_labels", LOCAL_LABELS, 0),
    ("ri_local_labels_moves", dict(LOCAL_LABELS, passf8_ri_ps="nop\n.L_m:\n\tvmovups %ymm1,%ymm0"), 1),
)

# self-test objects: (name, functions, marker, expected status); those with
# the marker get the [re | im] kernels of ri_all
CASES = (
    ("copy", ("pffft_v3_transform", "pffft_v3_transform_ordered", "pffft_v3_x"), True, 0),
    ("copy_coverage", ("pffft_v3_transform", "pffft_v3_transform_ordered", "_sub_I_00100_0", "_sub_D_00100_1"),
     True, 0),
    ("copy_other", ("pffft_v3_transform", "pffft_v3_transform_ordered", "pffft_internal_v3_unit_built"), True, 1),
    ("copy_short", ("pffft_v3_transform", "pffft_v3_transform_ordered", "v3_x"), True, 1),
    ("copy_like_coverage", ("pffft_v3_transform", "pffft_v3_transform_ordered", "_sub_I_foo"), True, 1),
    ("copy_no_entries", ("pffft_v3_x",), True, 1),
    ("copy_one_entry", ("pffft_v3_transform",), True, 1),
    ("empty", (), False, 0),
    ("copy_clang_coverage", ("pffft_v3_transform", "pffft_v3_transform_ordered", "__llvm_gcov_init",
                             "__llvm_gcov_reset", "__llvm_gcov_writeout"), True, 0),
    ("copy_like_clang_coverage", ("pffft_v3_transform", "pffft_v3_transform_ordered", "__llvm_x"), True, 1),
    ("empty_coverage", ("_sub_I_00100_0",), False, 0),
    ("empty_clang_coverage", ("__llvm_gcov_init",), False, 0),
    ("empty_with_function", ("pffft_internal_v3_unit_built",), False, 1),
    ("empty_with_v3_function", ("pffft_v3_x",), False, 1),
)


def write_object(cc, tmp, name, functions, marker, kernels, tag, labels=False, flags=(), hidden=False,
                 same_name=False):
    """an object with these functions (bodies: ret), kernels (name ->
    body, prefixed; with `labels`, local labels without a symbol type
    instead of functions) and markers"""
    src, obj = os.path.join(tmp, name + ".s"), os.path.join(tmp, name + ".o")
    with open(src, "w") as fh:
        fh.write("\t.text\n")
        bodies = [(f, "") for f in functions] + [(PREFIX + k, b) for k, b in kernels.items()]
        for index, (f, body) in enumerate(bodies):
            if labels and f not in functions:
                fh.write(f"{f}:\n\t{body}\n\tret\n")
                continue
            if same_name:
                # a .text section of its own for each function, all named
                # .text (as -fno-unique-section-names makes them)
                fh.write(f'\t.section .text,"ax",@progbits,unique,{index + 1}\n')
            fh.write(f"\t.globl {f}\n\t.type {f}, @function\n{f}:\n")
            if hidden:
                fh.write(f"\t.hidden {f}\n")
            if body:
                fh.write(f"\t{body}\n")
            fh.write(f"\tret\n\t.size {f}, .-{f}\n")
        fh.write("\t.section .rodata\n\t.globl pffft_v3_tu_built\npffft_v3_tu_built:\n")
        fh.write(f"\t.long {int(marker)}\n")
        if marker:
            fh.write('\t.asciz "pffft-v3-copy:built"\n')
        if tag is not None:
            fh.write(f'\t.asciz "pffft-v3-ri:{tag}"\n')
    subprocess.run([cc, *flags, "-c", src, "-o", obj], check=True)
    return obj


def self_test(objdump, cc):
    status = 0
    with tempfile.TemporaryDirectory() as tmp:
        for name, kernels, tag, want in KERNEL_CASES:
            obj = write_object(cc, tmp, name, ENTRIES, True, kernels, tag)
            got = check(objdump, [obj])
            print(f"{'ok  ' if got == want else 'FAIL'} {name}: status {got}, expected {want}")
            status |= got != want
        for name, want in LABEL_CASES:
            obj = write_object(cc, tmp, name, ENTRIES, True, KERNELS, "6", labels=True)
            got = check(objdump, [obj])
            print(f"{'ok  ' if got == want else 'FAIL'} {name}: status {got}, expected {want}")
            status |= got != want
        # hidden symbols, as in the library's objects: objdump prints the
        # visibility between the size and the name
        for name, kernels, want in (("ri_hidden", KERNELS, 0), ("ri_hidden_moves",
                                                               dict(KERNELS, passf4_ri_ps="vmovups %ymm1,%ymm0"), 1)):
            obj = write_object(cc, tmp, name, ENTRIES, True, kernels, "6", hidden=True)
            got = check(objdump, [obj])
            print(f"{'ok  ' if got == want else 'FAIL'} {name}: status {got}, expected {want}")
            status |= got != want
        # code sections of one name: rejected, even with the kernels there
        obj = write_object(cc, tmp, "ri_same_section_names", ENTRIES, True, KERNELS, "6", same_name=True)
        got = check(objdump, [obj])
        print(f"{'ok  ' if got == 1 else 'FAIL'} ri_same_section_names: status {got}, expected 1")
        status |= got != 1
        for name, kernels, want in KEPT_LABEL_CASES:
            obj = write_object(cc, tmp, name, ENTRIES, True, kernels, "6", flags=("-Wa,-L",))
            got = check(objdump, [obj])
            print(f"{'ok  ' if got == want else 'FAIL'} {name}: status {got}, expected {want}")
            status |= got != want
        for name, functions, marker, want in CASES:
            obj = write_object(cc, tmp, name, functions, marker, KERNELS if marker else {}, "6" if marker else None)
            got = check(objdump, [obj])
            print(f"{'ok  ' if got == want else 'FAIL'} {name}: status {got}, expected {want}")
            status |= got != want
            # --require-marker: the object without the copy fails, whatever
            # its functions; the others keep their verdicts
            want_required = 1 if not marker else want
            got = check(objdump, [obj], require_marker=True)
            print(f"{'ok  ' if got == want_required else 'FAIL'} {name}, marker required: status {got}, "
                  f"expected {want_required}")
            status |= got != want_required
    return status


def main(argv):
    objdump, files, cc, selftest = "objdump", [], None, False
    require_marker = os.environ.get("PFFFT_TEST_V3_UNUSED") == "1"
    while argv:
        a = argv.pop(0)
        if a == "--objdump":
            objdump = argv.pop(0)
        elif a == "--cc":
            cc = argv.pop(0)
        elif a == "--self-test":
            selftest = True
        elif a == "--require-marker":
            require_marker = True
        else:
            files.extend(x for x in a.split(";") if x)
    if selftest and cc:
        return self_test(objdump, cc)
    if not files:
        print(__doc__)
        return 2
    return check(objdump, files, require_marker)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
