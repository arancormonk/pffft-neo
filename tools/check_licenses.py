#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""Check SPDX headers, copyright lines, sidecars and retained notices in a source checkout."""

import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
PROJECT = "GPL-2.0-or-later"
# Files with upstream code, and the SHA-256 of the upstream notice at their top
# (upstream_notice()): every copyright line, and the license terms or the name
# of the file that holds them. A wrong or missing one is printed with its hash.
MIXED = {
    ".github/workflows/c-cpp.yml": "12601c2e0f0db06f87cab9ab9cd8a787977e034d090180e774c925225c476fdb",
    "CMakeLists.txt": "12601c2e0f0db06f87cab9ab9cd8a787977e034d090180e774c925225c476fdb",
    "include/pffft/pffft.h": "359defe1f16cde7fe9144497ac864c30935a4becb16ca66f024415b4dc027456",
    "src/pffft_codelets_impl.h": "75a76435381ae65db945689f5bb6b8823de465ddfbe5510989f7febef6e5e788",
    "src/pffft_common.c": "42d77eb5548bd6426ad4437abc4da4ef932985682e327674b86bce14903b2fd5",
    "src/pffft_cplx_impl.h": "75a76435381ae65db945689f5bb6b8823de465ddfbe5510989f7febef6e5e788",
    "src/pffft_impl.h": "3b85a6ef053087a58bd9177a172b16563882a12ea12b3186f53b2196ed04da7a",
    "src/pffft_internal.h": "918372b7e4dae3329694d7a869544324776b7974d97a127409aeed28b9a74104",
    "src/pffft_passes_impl.h": "75a76435381ae65db945689f5bb6b8823de465ddfbe5510989f7febef6e5e788",
    "src/pffft_priv_impl.h": "75a76435381ae65db945689f5bb6b8823de465ddfbe5510989f7febef6e5e788",
    "src/pffft_real_impl.h": "75a76435381ae65db945689f5bb6b8823de465ddfbe5510989f7febef6e5e788",
    "src/pffft_setup.h": "42d77eb5548bd6426ad4437abc4da4ef932985682e327674b86bce14903b2fd5",
    "src/pffft_short_tu.c": "42d77eb5548bd6426ad4437abc4da4ef932985682e327674b86bce14903b2fd5",
    "src/pffft_v3_impl.h": "42d77eb5548bd6426ad4437abc4da4ef932985682e327674b86bce14903b2fd5",
    "src/pffft_wide_api.h": "5e8d906e35635c660e926ddcb76ece57214a79351f7322a473da0414c35c635a",
    "src/pffft_wide_impl.h": "42d77eb5548bd6426ad4437abc4da4ef932985682e327674b86bce14903b2fd5",
    "src/simd/pf_float.h": "9f534808dcfbf5a765f06d9f3ce3f5e90d4fedc4f67c628fe827067c86d5572d",
    "src/simd/pf_fma_x86.h": "f4dd9749a0d550138990af8ee39990f63dc23321c5aa32ac2ada3d0a3d4c92a1",
    "src/simd/pf_neon_float.h": "9f534808dcfbf5a765f06d9f3ce3f5e90d4fedc4f67c628fe827067c86d5572d",
    "src/simd/pf_scalar_float.h": "815c6c04b0cf10f41c53c33ed6536f88f8627a8e857639162f691facc964bdab",
    "src/simd/pf_sse1_float.h": "9f534808dcfbf5a765f06d9f3ce3f5e90d4fedc4f67c628fe827067c86d5572d",
    "tests/CMakeLists.txt": "12601c2e0f0db06f87cab9ab9cd8a787977e034d090180e774c925225c476fdb",
    "tests/test_fft_factors.c": "12601c2e0f0db06f87cab9ab9cd8a787977e034d090180e774c925225c476fdb",
    "tests/test_pffft.c": "c95c1a9cef6623bc559d62f880b87cb49a1534014b4816013e2c0b70c225a1b2",
}
NOTICES = {
    "LICENSE": "640d90f6ee401241ff62834d0d1b33f83049e99b8bfdfa04ed1b0a1635dde3e7",
    "third_party/pffft/LICENSE.txt": "6c99fce38c991ff104307ecebe20ff014b5e1f5d9e3426da292da8417c7a78cd",
    "third_party/pffft/LicenseRef-PFFFT.txt": "41d7038945074b5106f46f10dd058ee85299ac4bf41bb4840d4dfaaaced77108",
}
HEADER = re.compile(r"(?:(?://|#|/\*|<!--)\s*)?SPDX-License-Identifier:\s*(.*?)\s*(?:\*/|-->)?")

COPYRIGHT = re.compile(
    r"(?:Copyright \(C\)|SPDX-FileCopyrightText:) \d{4}(?:-\d{4})? (?:by )?arancormonk <[^\s<>]+@[^\s<>]+>")
FOREIGN = re.compile(r"SPDX-FileCopyrightText:|(?:Copyright|\(c\)|\u00a9)\W+(?:\(c\)\W*)?\d{4}", re.IGNORECASE)
UPSTREAM = re.compile(r"Copyright \(c\) .*?(?:third_party/pffft/LicenseRef-PFFFT\.txt(?!\S)|SOFTWARE\.|DAMAGE\.)")
C_COMMENTS = re.compile(r"(?:\s*(?:/\*.*?\*/|//[^\n]*))*", re.DOTALL)
OTHER_COMMENTS = re.compile(r"(?:\s*(?:#[^\n]*|<!--.*?-->))*", re.DOTALL)


def top_comment(name, text):
    """The comments before the first line of code."""
    is_c = name.endswith((".c", ".h", ".cc", ".cpp", ".cxx", ".hh", ".hpp", ".hxx", ".S"))
    return (C_COMMENTS if is_c else OTHER_COMMENTS).match(text)[0]


def upstream_notice(comment):
    """The upstream notice in a comment, without its line breaks and comment marks, or None."""
    words = re.sub(r"(?m)^\s*(?:#|\*|//)", " ", re.sub(r"/\*|\*/|<!--|-->", " ", comment)).split()
    match = UPSTREAM.search(" ".join(words))
    return match and match[0]


def project_files():
    paths = {ROOT / name for name in (
        "CMakeLists.txt", "CMakePresets.json", "README.md", ".clang-format",
        ".clang-format-ignore", ".clang-tidy", ".gitignore",
    )}
    for directory in ("include", "src", "tests", "tools", "benchmarks", "docs", ".github", ".githooks"):
        for path in (ROOT / directory).rglob("*"):
            if path.is_file() and "__pycache__" not in path.parts and path.suffix != ".license":
                paths.add(path)
    # in a Git checkout also every other tracked file, wherever it is
    if (ROOT / ".git").exists():
        # (a container's root does not own the checkout, which git refuses unless told that it is safe)
        command = ["git", "-c", f"safe.directory={ROOT}", "-C", str(ROOT), "ls-files", "-z"]
        tracked = subprocess.run(command, check=True, stdout=subprocess.PIPE)
        for name in os.fsdecode(tracked.stdout).split("\0"):
            if name and name not in NOTICES and not name.endswith(".license"):
                paths.add(ROOT / name)
    return sorted(paths)


def main():
    errors = []
    files = project_files()
    for path in files:
        name = path.relative_to(ROOT).as_posix()
        expected = PROJECT + " AND LicenseRef-PFFFT" if name in MIXED else PROJECT
        header = path.with_suffix(".json.license") if path.suffix == ".json" else path
        if not path.is_file() or not header.is_file():
            errors.append(f"{name}: missing file or SPDX sidecar")
            continue
        text = header.read_text(encoding="utf-8")
        first, second = (text + "\n\n").split("\n")[:2]
        first, second = first.strip(), second.strip()
        line = second if first.startswith(("#!", "SPDX-FileCopyrightText:")) else first
        match = HEADER.fullmatch(line)
        if not match or match[1] != expected:
            errors.append(f"{name}: expected SPDX-License-Identifier: {expected}")
        comment = text if header.suffix == ".license" else top_comment(name, text)
        if not COPYRIGHT.search(comment):
            errors.append(f"{name}: no copyright line of the project at the top")
        notice = upstream_notice(comment)
        digest = hashlib.sha256(notice.encode("utf-8")).hexdigest() if notice else "none"
        if name in MIXED:
            if digest != MIXED[name]:
                errors.append(f"{name}: missing or changed upstream notice at the top (its hash: {digest})")
        elif FOREIGN.search(COPYRIGHT.sub("", comment)):
            errors.append(f"{name}: a copyright notice of others, but not in MIXED (its hash: {digest})")
    for name, expected in NOTICES.items():
        path = ROOT / name
        if not path.is_file() or hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest() != expected:
            errors.append(f"{name}: missing or changed license text")
    for error in errors:
        print(error, file=sys.stderr)
    if not errors:
        print(f"Verified license headers for {len(files)} files and {len(NOTICES)} license texts.")
    return bool(errors)


if __name__ == "__main__":
    sys.exit(main())
