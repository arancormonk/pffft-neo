#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""Verdicts of accuracy_compare.py on synthetic fft_accuracy rows."""

import argparse
import contextlib
import io
import itertools
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import textwrap
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import accuracy_compare  # noqa: E402

META = {"simd_arch": "SSE1", "simd_size": "4", "w8": "1", "hash_only": "0"}
SIZES = (16, 32, 48, 64, 80, 96)


def rows(backend="native", rms=1e-7):
    """Identical-looking rows of one backend at SIZES."""
    out = {}
    for n, direction, order in itertools.product(SIZES, ("forward", "backward"), ("ordered", "unordered")):
        key = (backend, "complex", n, direction, order)
        out[key] = dict(backend=backend, lanes=4, kind="complex", n=n, direction=direction, order=order,
                        factors="4x4", df="0", inputs=512, rms=rms, max=2 * rms, in_hash=f"in{n}{direction}",
                        hash=f"out{n}{direction}{order}", checks="")
    return out


def verdict(a, b, b_meta=None, **options):
    args = argparse.Namespace(case_tol=0.05, class_tol=0.01, bits=False, verbose=False, backends=None)
    for name, value in options.items():
        setattr(args, name, value)
    with contextlib.redirect_stdout(io.StringIO()):
        failed, merged = accuracy_compare.compare(META, a, [], b_meta or META, b, [], args)
    return failed, merged


def change(table, n, direction="forward", **fields):
    for order in ("ordered", "unordered"):
        table[("native", "complex", n, direction, order)].update(fields)


class Verdicts(unittest.TestCase):
    def test_identical_builds_pass(self):
        failed, merged = verdict(rows(), rows(), bits=True)
        self.assertEqual(failed, [])
        self.assertTrue(all(m["identical"] for m in merged))

    def test_small_change_passes_but_is_not_identical(self):
        b = rows()
        change(b, 48, hash="other", rms=1.02e-7)
        failed, merged = verdict(rows(), b)
        self.assertEqual(failed, [])
        self.assertEqual(sum(1 - m["identical"] for m in merged), 2)
        failed, _ = verdict(rows(), b, bits=True)
        self.assertTrue(any("--bits" in f for f in failed))

    def test_case_regression_fails(self):
        b = rows()
        change(b, 48, hash="other", rms=1.06e-7)
        failed, _ = verdict(rows(), b, class_tol=1.0)
        self.assertTrue(any("native complex 48 forward ordered: less accurate" in f for f in failed))

    def test_class_regression_fails(self):
        b = rows()
        for n in SIZES:
            change(b, n, hash="other", rms=1.03e-7)
        failed, _ = verdict(rows(), b)
        self.assertTrue(any("less accurate on average" in f for f in failed))

    def test_family_regression_fails(self):
        b = rows()
        for n in (48, 96):  # the sizes with a factor 3
            change(b, n, hash="other", rms=1.03e-7)
        failed, _ = verdict(rows(), b)
        self.assertTrue(any("3* sizes: less accurate on average" in f for f in failed))

    def test_missing_case_fails(self):
        b = rows()
        del b[("native", "complex", 64, "forward", "ordered")]
        failed, _ = verdict(rows(), b)
        self.assertTrue(any("only in the baseline" in f for f in failed))

    def test_schedule_rows_may_disappear(self):
        a = {**rows(), **rows("native-df")}
        failed, merged = verdict(a, rows())
        self.assertEqual(failed, [])
        self.assertEqual(sum(m["coverage"] == "baseline_only" for m in merged), len(rows("native-df")))
        failed, _ = verdict(a, rows(), backends=["native", "native-df"])
        self.assertTrue(any("only in the baseline" in f for f in failed))

    def test_nothing_compared_fails(self):
        failed, _ = verdict({}, {}, bits=True)
        self.assertTrue(any("no case in both builds" in f for f in failed))

    def test_wide_availability_change_fails(self):
        failed, _ = verdict(rows(), rows(), b_meta={**META, "w8": "0"})
        self.assertTrue(any("8-lane backend" in f for f in failed))

    def test_auto_dispatch_change_keeps_identity(self):
        a, b = rows("auto"), rows("auto")
        for order in ("ordered", "unordered"):
            b[("auto", "complex", 64, "forward", order)]["lanes"] = 8
        failed, merged = verdict(a, b, bits=True)
        self.assertEqual(failed, [])
        self.assertTrue(all(m["identical"] for m in merged))

    def test_requested_backend_without_rows_fails(self):
        failed, _ = verdict(rows(), rows(), backends=["native", "w8"])
        self.assertTrue(any("requested backend w8" in f for f in failed))

    def test_check_failure_fails(self):
        b = rows()
        change(b, 32, checks="inplace")
        failed, _ = verdict(rows(), b)
        self.assertTrue(any("fail a check" in f for f in failed))

    def test_zero_errors(self):
        a, b = rows(), rows()
        change(a, 16, rms=0.0)
        change(b, 16, rms=0.0)
        self.assertEqual(verdict(a, b)[0], [])
        change(b, 16, rms=1e-9, hash="other")
        failed, _ = verdict(a, b)
        self.assertTrue(any("native complex 16 forward ordered: less accurate" in f for f in failed))
        failed, _ = verdict(b, a)
        self.assertEqual(failed, [])

    def test_different_inputs_fail(self):
        b = rows()
        change(b, 80, in_hash="other")
        failed, _ = verdict(rows(), b)
        self.assertTrue(any("different inputs" in f for f in failed))

    def test_mapped_backend_compares_with_the_base(self):
        # --map native-base=native: the candidate's native SSE rows against
        # an older build's native rows
        b = accuracy_compare.rename(rows("native-base"), {"native-base": "native"})
        self.assertEqual(set(b), set(rows()))
        self.assertTrue(all(r["backend"] == "native" for r in b.values()))
        failed, merged = verdict(rows(), b, bits=True, backends=["native"])
        self.assertEqual(failed, [])
        self.assertTrue(all(m["identical"] for m in merged))
        del b[("native", "complex", 64, "forward", "ordered")]
        failed, _ = verdict(rows(), b, backends=["native"], mapped=True)
        self.assertTrue(any("only in the baseline" in f for f in failed))

    def test_repeated_list_options_add_up(self):
        _, args = accuracy_compare.arguments(["a", "b", "--map", "native-v3=native", "--map", "w8=w8",
                                              "--sizes", "128", "--sizes", "256", "--kinds", "real",
                                              "--kinds", "complex"])
        self.assertEqual((args.map, args.sizes, args.kinds),
                         (["native-v3=native", "w8=w8"], [128, 256], ["real", "complex"]))
        _, args = accuracy_compare.arguments(["a", "b", "--backends", "native", "--backends", "w8"])
        self.assertEqual(args.backends, ["native", "w8"])

    def test_kernel_backends_parse(self):
        # the [re | im] kernels forced and never taken, by schedule, and
        # either compared with the 4-lane FMA rows of another build
        _, args = accuracy_compare.arguments(["a", "b", "--backends", "native-v3-ri", "native-v3-nori-split",
                                              "native-v3-ri-df", "native-v3-nori-bf"])
        self.assertEqual(args.backends, ["native-v3-ri", "native-v3-nori-split", "native-v3-ri-df",
                                         "native-v3-nori-bf"])
        _, args = accuracy_compare.arguments(["a", "b", "--map", "native-v3-ri=native-v3"])
        self.assertEqual(args.map, ["native-v3-ri=native-v3"])
        self.assertIn("native-v3-ri-split", accuracy_compare.SCHEDULED)
        self.assertNotIn("native-v3-ri", accuracy_compare.SCHEDULED)

    def test_rename_takes_only_the_mapped_backends(self):
        with self.assertRaises(accuracy_compare.Error):
            accuracy_compare.rename(rows("native"), {"native-v3": "native"})
        both = dict(rows("native-v3"))
        both.update(rows("native-v3-bf"))
        with self.assertRaises(accuracy_compare.Error):
            accuracy_compare.rename(both, {"native-v3": "native", "native-v3-bf": "native"})
        with self.assertRaises(accuracy_compare.Error):
            accuracy_compare.requested_only(rows("w8"), ["native"], "baseline")
        accuracy_compare.requested_only(rows("native"), ["native"], "baseline")

    def test_mapped_pair_needs_the_same_cases(self):
        # a case only the candidate made fails a mapped comparison; an
        # unmapped one notes it, as before
        a = rows()
        b = accuracy_compare.rename(rows("native-base"), {"native-base": "native"})
        del a[("native", "complex", 64, "forward", "ordered")]
        failed, _ = verdict(a, b, bits=True, backends=["native"], mapped=True)
        self.assertTrue(any("only in the candidate of a mapped comparison" in f for f in failed))
        failed, _ = verdict(a, rows(), bits=True, backends=["native"])
        self.assertEqual(failed, [])
        failed, _ = verdict(rows(), b, bits=True, backends=["native"], mapped=True)
        self.assertEqual(failed, [])

    def test_v3_column_is_optional(self):
        def output(columns, extra):
            lines = ["# simd_arch=SSE1", ",".join(columns)]
            for row in rows().values():
                lines.append(",".join(str(row[c]) for c in accuracy_compare.COLUMNS) + extra)
            lines.append("# end cases=6 failures=0")
            return "\n".join(lines)

        _, old, _ = accuracy_compare.parse([output(accuracy_compare.COLUMNS, "")], "old")
        _, new, _ = accuracy_compare.parse([output(accuracy_compare.COLUMNS_V3, ",1")], "new")
        self.assertEqual(set(old), set(new))
        self.assertEqual(next(iter(new.values()))["v3"], "1")
        with self.assertRaises(accuracy_compare.Error):
            accuracy_compare.parse([output(accuracy_compare.COLUMNS_V3, "")], "short rows")

    def test_lane_change_fails_outside_auto(self):
        b = rows()
        change(b, 64, lanes=8)
        failed, _ = verdict(rows(), b)
        self.assertTrue(any("lanes in the baseline" in f for f in failed))

    def test_mapped_auto_keeps_its_dispatch(self):
        # --map auto=native: the candidate's automatic rows (8 lanes at a
        # size) against the baseline's native ones; and the reverse,
        # --map native=auto; a mapped pair without auto must keep its lanes
        auto = rows("auto")
        for key in auto:
            if key[2] == 64:
                auto[key]["lanes"] = 8
        b = accuracy_compare.rename(auto, {"auto": "native"})
        self.assertTrue(all(r["mapped_from"] == "auto" for r in b.values()))
        failed, _ = verdict(rows(), b, backends=["native"], mapped=True)
        self.assertEqual(failed, [])
        a = {("auto",) + k[1:]: dict(r, backend="auto") for k, r in b.items()}
        b = accuracy_compare.rename(rows("native"), {"native": "auto"})
        failed, _ = verdict(a, b, backends=["auto"], mapped=True)
        self.assertEqual(failed, [])
        b = rows("native-v3")
        for key in b:
            if key[2] == 64:
                b[key]["lanes"] = 8
        failed, _ = verdict(rows(), accuracy_compare.rename(b, {"native-v3": "native"}), backends=["native"],
                            mapped=True)
        self.assertTrue(any("lanes in the baseline" in f for f in failed))

    def test_repeated_values_reach_the_driver_once(self):
        _, args = accuracy_compare.arguments(["a", "b", "--sizes", "128", "256", "--sizes", "256", "512",
                                              "--kinds", "real", "--kinds", "real", "complex"])
        options = accuracy_compare.driver_options(args)
        self.assertEqual(options[options.index("--sizes") + 1], "128,256,512")
        self.assertEqual(options[options.index("--kinds") + 1], "real,complex")
        # a case the driver still makes twice is rejected
        line = ",".join(str(rows()[("native", "complex", 16, "forward", "ordered")][c])
                        for c in accuracy_compare.COLUMNS)
        with self.assertRaises(accuracy_compare.Error):
            accuracy_compare.parse(["\n".join([",".join(accuracy_compare.COLUMNS), line, line])], "twice")


# A stand-in for fft_accuracy: it prints the rows of rows("native") and,
# with FAKE_ACCURACY_FAULT set, the fault (a failed check or an error line)
# with the exit status and footer of a build whose check failed.
FAKE = textwrap.dedent("""\
    import os, sys
    sys.path.insert(0, {tools!r})
    import test_accuracy_compare as t
    fault = os.environ.get("FAKE_ACCURACY_FAULT", "")
    shard, shards = map(int, sys.argv[sys.argv.index("--shard") + 1].split("/"))
    for key, value in t.META.items():
        print(f"# {{key}}={{value}}")
    print(",".join(t.accuracy_compare.COLUMNS))
    failures = 0
    for i, row in enumerate(t.rows().values()):
        if i % shards != shard:
            continue
        if fault == "check" and i == 0:
            row = dict(row, checks="split")
            failures += 1
        print(",".join(str(row[c]) for c in t.accuracy_compare.COLUMNS))
    if fault == "error" and shard == 0:
        print("# error: native-split complex 64: no breadth-first setup to compare with")
        failures += 1
    print(f"# end cases={{len(t.SIZES)}} failures={{failures}}")
    sys.exit(1 if failures else 0)
    """)


class TopLevel(unittest.TestCase):
    """The command itself: a fault that fft_accuracy reports makes it fail."""

    def run_compare(self, fault, *options):
        tools = str(Path(__file__).resolve().parent)
        with tempfile.TemporaryDirectory() as tmp:
            fake = Path(tmp) / "fake_fft_accuracy.py"
            fake.write_text(FAKE.format(tools=tools), encoding="utf-8")
            # accuracy_compare.py runs the executables directly
            wrapper = Path(tmp) / "run"
            wrapper.write_text(f"#!/bin/sh\nexec {shlex.quote(sys.executable)} {shlex.quote(str(fake))} \"$@\"\n",
                               encoding="utf-8")
            wrapper.chmod(0o755)
            command = [sys.executable, str(Path(tools) / "accuracy_compare.py"), str(wrapper), str(wrapper),
                       "--jobs", "2", *options]
            env = dict(os.environ, FAKE_ACCURACY_FAULT=fault)
            return subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env,
                                  check=False)

    @unittest.skipIf(os.name != "posix", "needs a POSIX shell for the stand-in executable")
    def test_mapped_backend_the_driver_lacks_fails(self):
        # the stand-in has only native rows: a pair that asks for native-v3
        # must not pass on them
        result = self.run_compare("", "--map", "native-v3=native", "--bits")
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("which --map did not ask for", result.stdout)
        self.assertNotIn("PASSED", result.stdout)

    @unittest.skipIf(os.name != "posix", "needs a POSIX shell for the stand-in executable")
    def test_clean_run_passes(self):
        result = self.run_compare("")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("PASSED", result.stdout)

    @unittest.skipIf(os.name != "posix", "needs a POSIX shell for the stand-in executable")
    def test_split_check_fails(self):
        result = self.run_compare("check")
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("fail a check within a build", result.stdout)

    @unittest.skipIf(os.name != "posix", "needs a POSIX shell for the stand-in executable")
    def test_error_line_fails(self):
        result = self.run_compare("error")
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("errors in the baseline", result.stdout)


if __name__ == "__main__":
    unittest.main()
