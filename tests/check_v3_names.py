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
# the instrumentation functions of a unit: GCC's constructors and
# destructors, Clang's coverage and profile functions
COMPILER = re.compile(r"_sub_[ID]_[0-9]{5}_[0-9]+|__llvm_(gcov|profile)_[a-z0-9_]+")


def function_names(objdump, path):
    """the function symbols an ELF object defines"""
    out = subprocess.run([objdump, "-t", "-w", path], check=True, stdout=subprocess.PIPE, text=True).stdout
    names = []
    for line in out.splitlines():
        p = line.split()
        # value flags... section size name; "F": a function
        if len(p) >= 5 and re.fullmatch(r"[0-9a-f]{8,16}", p[0]) and "F" in p[1:-3] and p[-3] != "*UND*":
            names.append(p[-1])
    return names


def check(objdump, files, require_marker=False):
    status = 0
    for path in files:
        with open(path, "rb") as fh:
            copy = MARKER in fh.read()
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
    return status


# self-test objects: (name, functions, marker, expected status)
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


def self_test(objdump, cc):
    status = 0
    with tempfile.TemporaryDirectory() as tmp:
        for name, functions, marker, want in CASES:
            src, obj = os.path.join(tmp, name + ".s"), os.path.join(tmp, name + ".o")
            with open(src, "w") as fh:
                fh.write("\t.text\n")
                for f in functions:
                    fh.write(f"\t.globl {f}\n\t.type {f}, @function\n{f}:\n\tret\n\t.size {f}, .-{f}\n")
                fh.write("\t.section .rodata\n\t.globl pffft_v3_tu_built\npffft_v3_tu_built:\n")
                fh.write(f"\t.long {int(marker)}\n")
                if marker:
                    fh.write('\t.asciz "pffft-v3-copy:built"\n')
            subprocess.run([cc, "-c", src, "-o", obj], check=True)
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
