#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""Self-test of tools/arm_bench_report.py on made-up outputs of tools/arm_bench.sh: a complete
run passes with verdicts; an empty timing directory, missing operations, missing samples, a
schedule row twice instead of another, a default build without its Arm class or with a wrong
one, and timings on eight lanes fail; incomplete cases get no verdict."""

import csv
from pathlib import Path
import subprocess
import sys
import tempfile

REPORT = Path(__file__).resolve().parent / "arm_bench_report.py"
TIMING_COLUMNS = ("build", "precision", "backend", "kind", "operation", "n", "repeat",
                  "iterations", "seconds", "ns_per_call", "checksum")
SCHEDULE_COLUMNS = ("backend", "lanes", "kind", "n", "direction", "order", "factors", "df", "inputs",
                    "rms", "max", "in_hash", "hash", "checks")
PLANS = {256: "4x4x4", 48000: "5x5x5x4x4x6", 65536: "4x4x4x4x4x4x4"}
OPERATIONS = ("forward", "backward")
ALL_MODES = ("forward", "backward", "ordered-forward", "ordered-backward", "inplace-forward",
             "inplace-backward", "inplace-ordered-forward", "inplace-ordered-backward")
SAMPLES = 3
COMPARISONS = (("bf", "df0"), ("bf", "bf2"), ("bf", "default"))


def df_levels(label, n):
    """the depth-first levels each build must record: bf never, df0 where the plan allows, the
    default (class 1: 512 KiB) from 65536 points"""
    if PLANS[n].startswith("5") or label == "bf" or (label == "default" and 8 * n < (512 << 10)):
        return 0
    return 1 if n == 256 else 3


def write_run(out, arm_class="1", backend="NEON-x4", operations=OPERATIONS):
    (out / "schedule").mkdir(parents=True)
    (out / "timing").mkdir()
    (out / "expected.txt").write_text(
        f"min_bytes 0\nkinds complex\nsizes 256 48000 65536\noperations {' '.join(operations)}\n"
        f"samples {SAMPLES}\ndefault 1\n" + "".join(f"comparison {b} {c}\n" for b, c in COMPARISONS),
        encoding="utf-8")
    for label in ("bf", "df0", "default"):
        with (out / "schedule" / f"{label}.csv").open("w", newline="", encoding="utf-8") as stream:
            stream.write("# fft_accuracy 1\n# simd_arch=NEON\n# simd_size=4\n")
            if arm_class is not None:
                stream.write(f"# arm_class={arm_class}\n")
            writer = csv.writer(stream)
            writer.writerow(SCHEDULE_COLUMNS)
            for n, plan in PLANS.items():
                for direction in ("forward", "backward"):
                    for order in ("ordered", "unordered"):
                        writer.writerow(("auto", 4, "complex", n, direction, order, plan, df_levels(label, n), 1,
                                         "", "", "0", "0", ""))
            stream.write(f"# end cases={len(PLANS)} failures=0\n")
    for base, cand in COMPARISONS:
        for n in PLANS:
            with (out / "timing" / f"{base}-{cand}-complex-{n}.csv").open("w", newline="", encoding="utf-8") as stream:
                writer = csv.writer(stream)
                writer.writerow(TIMING_COLUMNS)
                for op in operations:
                    for repeat in range(SAMPLES):
                        for build, ns in ((base, 100.0), (cand, 90.0 + repeat)):
                            writer.writerow((build, "float", backend, "complex", op, n, repeat, 10, 0.1, ns, 0))


def run(out):
    result = subprocess.run([sys.executable, str(REPORT), str(out)], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, check=False)
    return result.returncode, result.stdout


def edit_csv(path, keep):
    """rewrite path, keeping the rows for which keep(row) is true"""
    with path.open(newline="", encoding="utf-8") as stream:
        lines = stream.read().splitlines()
    head = [i for i, line in enumerate(lines) if not line.startswith("#")][0]
    rows = [lines[head]] + [line for line in lines[head + 1:] if line.startswith("#") or keep(line)]
    path.write_text("\n".join(lines[:head] + rows) + "\n", encoding="utf-8")


def main():
    fails = 0

    def check(what, ok, output):
        nonlocal fails
        if not ok:
            fails += 1
            print(f"FAIL {what}\n{output}")

    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        out = base / "complete"
        write_run(out)
        rc, text = run(out)
        check("complete run passes", rc == 0 and "FAIL" not in text, text)
        check("complete run gives verdicts", text.count("bytes): faster") == 3 * len(PLANS), text)

        out = base / "empty"
        write_run(out)
        for path in (out / "timing").glob("*.csv"):
            path.unlink()
        rc, text = run(out)
        check("empty timing fails", rc == 1 and "no timing files" in text, text)

        out = base / "missing-operation"
        write_run(out)
        edit_csv(out / "timing" / "bf-df0-complex-65536.csv", lambda line: ",backward," not in line)
        rc, text = run(out)
        check("missing operation fails", rc == 1 and "65536 backward                  incomplete: no rows" in text, text)
        check("missing operation: no verdict", "65536 (   524288 bytes): incomplete (no verdict)" in text, text)
        check("missing operation: the other sizes keep theirs", text.count("bytes): faster") == 3 * len(PLANS) - 1, text)

        out = base / "missing-sample"
        write_run(out)
        edit_csv(out / "timing" / "bf-bf2-complex-256.csv", lambda line: not line.endswith(",2,10,0.1,92.0,0")
                 and ",2,10,0.1,100.0,0" not in line)
        rc, text = run(out)
        check("missing sample fails", rc == 1 and "repeats ['0', '1'], expected 0..2 once each" in text, text)

        check("verdicts name the timed modes", "faster in the 2 timed modes: forward, backward" in text, text)

        out = base / "all-modes"
        write_run(out, operations=ALL_MODES)
        rc, text = run(out)
        check("all eight modes: the all-modes verdict", rc == 0 and "faster in all eight transform modes" in text, text)

        out = base / "repeat-gap"
        write_run(out)
        path = out / "timing" / "bf-df0-complex-256.csv"
        path.write_text(path.read_text(encoding="utf-8").replace(",forward,256,2,", ",forward,256,3,"), encoding="utf-8")
        rc, text = run(out)
        check("repeats 0, 1, 3 are incomplete", rc == 1 and "repeats ['0', '1', '3']" in text, text)
        check("repeat gap: no verdict for that size", "256 (     2048 bytes): incomplete (no verdict)" in text, text)

        out = base / "repeat-twice"
        write_run(out)
        path = out / "timing" / "bf-df0-complex-256.csv"
        with path.open("a", newline="", encoding="utf-8") as stream:
            csv.writer(stream).writerow(("df0", "float", "NEON-x4", "complex", "forward", 256, 1, 10, 0.1, 150.0, 0))
        rc, text = run(out)
        check("a repeat twice is incomplete", rc == 1 and "df0 has repeats ['0', '1', '1', '2']" in text, text)
        check("the summary names the repeat rule",
              "FAIL 1 cases lack exactly one row per expected repeat (0 .. 2) per build" in text, text)

        out = base / "row-order"
        write_run(out)
        path = out / "timing" / "bf-df0-complex-256.csv"
        lines = path.read_text(encoding="utf-8").splitlines()
        body = [line for line in lines[1:] if not line.startswith("bf,")] + [line for line in lines[1:]
                                                                             if line.startswith("bf,")]
        path.write_text("\n".join([lines[0]] + body) + "\n", encoding="utf-8")
        rc, text = run(out)
        check("the direction does not follow the row order", rc == 0 and text.count("bytes): faster") == 3 * len(PLANS)
              and "df0 against bf" in text and "bf against df0" not in text, text)

        out = base / "first-row-gone"
        write_run(out)
        edit_csv(out / "timing" / "bf-df0-complex-256.csv", lambda line: not line.startswith("bf,float,NEON-x4,complex,forward,256,0,"))
        rc, text = run(out)
        check("a first row lost: that case incomplete, the rest reported", rc == 1
              and "bf has repeats ['1', '2']" in text and text.count("bytes): faster") == 3 * len(PLANS) - 1, text)

        out = base / "missing-file"
        write_run(out)
        (out / "timing" / "bf-default-complex-48000.csv").unlink()
        rc, text = run(out)
        check("missing comparison case fails", rc == 1 and "48000 forward" in text and "incomplete" in text, text)

        out = base / "duplicate-row"
        write_run(out)
        path = out / "schedule" / "bf.csv"
        lines = path.read_text(encoding="utf-8").splitlines()
        lines = [line.replace("backward,unordered", "forward,ordered") if line.startswith("auto,4,complex,256,")
                 else line for line in lines]
        path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        rc, text = run(out)
        check("a row twice instead of another fails", rc == 1 and "complex 256: rows" in text, text)

        out = base / "no-class"
        write_run(out, arm_class=None)
        rc, text = run(out)
        check("a default build without its class fails", rc == 1 and "Arm class None" in text, text)

        out = base / "wrong-class"
        write_run(out, arm_class="0")
        rc, text = run(out)
        check("a default build off its class threshold fails", rc == 1 and "default: complex 65536" in text, text)

        out = base / "no-probe"
        write_run(out, arm_class="-1")
        rc, text = run(out)
        check("a no-probe default build is checked against 8 MiB", rc == 1 and "default: complex 65536" in text, text)

        out = base / "eight-lanes"
        write_run(out, backend="SSE1-x8")
        rc, text = run(out)
        check("eight-lane timings fail", rc != 0 and "4 lanes" in text, text)
    if fails:
        print(f"{fails} check(s) failed")
        return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
