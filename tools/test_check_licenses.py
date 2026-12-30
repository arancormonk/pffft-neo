#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""Tests of tools/check_licenses.py, on a copy of the files that it checks."""

import contextlib
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import unittest.mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_licenses  # noqa: E402

SOURCE = check_licenses.ROOT
GIT = shutil.which("git")


class CheckLicenses(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.addCleanup(setattr, check_licenses, "ROOT", SOURCE)
        # (a hook's GIT_INDEX_FILE and the like would name the source's repository)
        variables = {key: value for key, value in os.environ.items() if not key.startswith("GIT_")}
        environment = unittest.mock.patch.dict(os.environ, variables, clear=True)
        environment.start()
        self.addCleanup(environment.stop)
        names = [path.relative_to(SOURCE) for path in check_licenses.project_files()]
        names += [name.with_suffix(".json.license") for name in names if name.suffix == ".json"]
        for name in names + [Path(name) for name in check_licenses.NOTICES]:
            (self.root / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(SOURCE / name, self.root / name)
        check_licenses.ROOT = self.root

    def errors(self):
        out = io.StringIO()
        with contextlib.redirect_stderr(out), contextlib.redirect_stdout(io.StringIO()):
            status = check_licenses.main()
        self.assertEqual(bool(status), bool(out.getvalue()))
        return out.getvalue()

    def change(self, name, pattern, replacement):
        """The checker's errors with the first match of pattern in a file replaced."""
        path = self.root / name
        text = path.read_text(encoding="utf-8")
        changed, count = re.subn(pattern, lambda _: replacement, text, count=1, flags=re.DOTALL)
        self.assertEqual(count, 1, (name, pattern))
        path.write_text(changed, encoding="utf-8")
        errors = self.errors()
        path.write_text(text, encoding="utf-8")
        return errors

    def test_accepted(self):
        self.assertEqual(self.errors(), "")
        for years in ("2027", "2026-2027"):
            self.assertEqual(self.change("src/pffft.c", r"\(C\) [\d-]+", f"(C) {years}"), "")
        # line breaks and comment marks of a notice may change
        self.assertEqual(self.change("src/pffft_common.c", r"Corporation[\s*]+for[\s*]+Atmospheric\s",
                                     "Corporation\n * for Atmospheric "), "")
        self.assertEqual(self.change("src/pffft_common.c", r"\s+Copyright \(c\) 2020",
                                     "\n */\n/* Copyright (c) 2020"), "")
        path = self.root / "src/pffft_common.c"
        path.write_bytes(path.read_bytes().replace(b"\n", b"\r\n"))
        self.assertEqual(self.errors(), "")

    def test_project_header(self):
        for name in ("src/pffft.c", "CMakeLists.txt", "CMakePresets.json.license", "tests/isa_audit/trans_ok.S"):
            self.assertIn("no copyright line", self.change(name, "arancormonk <", "somebody <"), name)
        self.assertIn("expected SPDX", self.change("src/pffft.c", "SPDX-License-Identifier", "License"))

    def test_upstream_notice(self):
        fma, common = "src/simd/pf_fma_x86.h", "src/pffft_common.c"
        for name, pattern, replacement in (
                (common, r"Copyright \(c\) 2020  Hayati Ayguen[^\n]*", ""),
                (common, r"Copyright \(c\) 2004 the University", ""),
                (fma, r"Copyright \(c\) 2024[^\n]*", ""),
                (fma, r"\(c\) 2013", "(c) 1996"),
                (common, r"LicenseRef-PFFFT\.txt", "LicenseRef-PFFFT.txt.bak"),
                (fma, r"- Neither the names.*?SUCH\s+DAMAGE\.", ""),
                # the path is in the code below the comment too
                ("CMakeLists.txt", r"# License terms and disclaimer[^\n]*\n", "")):
            self.assertIn("upstream notice", self.change(name, pattern, replacement), (name, pattern))

    def test_notice_in_project_file(self):
        for holder in ("Copyright (c) 2013  Julien Pommier", "Copyright (c) 2026 Marton Danoczy", "(c) 2004 UCAR",
                       "SPDX-FileCopyrightText: 2013 Julien Pommier"):
            self.assertIn("not in MIXED", self.change("src/pffft.c", r"\*/", f"*/\n/* {holder} */"), holder)

    def test_license_text(self):
        self.assertIn("license text", self.change("third_party/pffft/LicenseRef-PFFFT.txt", "2013", "2014"))

    @unittest.skipUnless(GIT, "needs git")
    def test_tracked_elsewhere(self):
        subprocess.run([GIT, "init", "-q", str(self.root)], check=True)
        (self.root / "elsewhere-1").mkdir()
        (self.root / "elsewhere-1/new.txt").write_text("text\n", encoding="utf-8")
        self.assertEqual(self.errors(), "")
        subprocess.run([GIT, "-C", str(self.root), "add", "elsewhere-1"], check=True)
        self.assertIn("elsewhere-1/new.txt: no copyright line", self.errors())
        # a checkout of another user, as in a container (the variable is git's own, for its tests)
        with unittest.mock.patch.dict(os.environ, GIT_TEST_ASSUME_DIFFERENT_OWNER="1"):
            self.assertIn("elsewhere-1/new.txt: no copyright line", self.errors())


if __name__ == "__main__":
    unittest.main()
