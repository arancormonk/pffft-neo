#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""Check that the targets compiling the library's code, or code linked
with it, compile with PFFFT's options in PFFFT's order: in the compile
commands of a build (compile_commands.json), the options of pffft.c in
PFFFT come first, unchanged, in each of theirs (the variant objects add
-fno-lto after them, some tests flags of their own). Definitions, include
directories, outputs, dependency files and the flags of target properties
(-fPIC, -fPIE, -fvisibility=) are left out of the comparison.

usage: check_options.py BUILD_DIR
"""
import json
import os
import shlex
import sys

# targets of CMakeLists.txt and tests/CMakeLists.txt that take PFFFT's
# options (those not built in a configuration are absent)
TARGETS = (
    "pffft_prefetch_object",
    "pffft_lines_object",
    "pffft_v3_object",
    "pffft_wide_object",
    "pffft_lines_instrumented",
    "pffft_v3_ri_object",
    "pffft_v3_instrumented",
    "test_struct_buffers",
    "test_struct_buffers_scalar4",
    "test_pffft_passes_float",
    "test_pffft_twiddles_strict",
    "test_pffft_wide",
)
# the variant objects among them (a build has one at least)
VARIANTS = ("pffft_prefetch_object", "pffft_lines_object", "pffft_v3_object", "pffft_wide_object")
WITH_VALUE = {"-o", "-c", "-MT", "-MF", "-MQ", "-I", "-isystem", "-D", "-include"}


def options(entry):
    args = entry["arguments"] if "arguments" in entry else shlex.split(entry["command"])
    out, skip = [], False
    for a in args[1:]:
        if skip:
            skip = False
            continue
        if a in WITH_VALUE:
            skip = True
            continue
        # (position-independent code and visibility are target properties
        # that the tests do not set)
        if a.startswith(("-D", "-I", "-MD", "-MMD", "-fvisibility=")) or a in ("-fPIC", "-fPIE") or not a.startswith("-"):
            continue
        out.append(a)
    return out


def target_of(entry):
    out = entry.get("output", "")
    if not out:
        args = entry["arguments"] if "arguments" in entry else shlex.split(entry["command"])
        out = args[args.index("-o") + 1] if "-o" in args else ""
    parts = out.replace("\\", "/").split("/")
    for p in parts:
        if p.endswith(".dir"):
            return p[: -len(".dir")]
    return None


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    with open(os.path.join(sys.argv[1], "compile_commands.json")) as fh:
        entries = json.load(fh)
    base = [e for e in entries if target_of(e) == "PFFFT" and e["file"].replace("\\", "/").endswith("src/pffft.c")]
    if len(base) != 1:
        print(f"pffft.c of PFFFT: {len(base)} compile commands")
        return 1
    want = options(base[0])
    status, checked = 0, 0
    for e in entries:
        t = target_of(e)
        if t not in TARGETS:
            continue
        got = options(e)
        checked += 1
        if got[: len(want)] != want:
            print(f"{t} ({os.path.basename(e['file'])}): options {got}, expected first {want}")
            status = 1
    variants = {target_of(e) for e in entries} & set(VARIANTS)
    if not variants:
        print(f"{checked} compile commands checked: a variant object ({', '.join(VARIANTS)}) expected among them")
        status = 1
    if status == 0:
        print(f"{checked} compile commands with PFFFT's options in its order: {' '.join(want)}")
    return status


if __name__ == "__main__":
    sys.exit(main())
