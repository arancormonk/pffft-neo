#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""Report of a tools/arm_bench.sh run: the schedule checks and the paired timings.

Schedules (OUTDIR/schedule/LABEL.csv, fft_accuracy --backends auto): every requested case
must be there with four lanes, each of its four rows (forward and backward, ordered and not)
exactly once; real transforms and plans that cannot run depth first never
do; a build "bf" never, a build "dfV" exactly from V bytes per buffer on, and the default build
from the threshold of the Arm CPU class it recorded (PFFFT_ARM_CLASS_*, or -1 for a build without
the probe, which takes the threshold of other CPUs: the defaults of src/pffft_pass_config.h, as
that build has no overrides). A default build without that record, or with another value,
fails. A plan
can run depth first as cfft_df_top() decides with four lanes: at least three passes, the first
of radix 4. A failed check makes the exit status 1.

The run's settings come from OUTDIR/expected.txt: the comparisons, kinds, sizes, operations,
thresholds and samples. Every comparison, kind, valid size and operation must have one pair per
sample: the repeats 0 .. samples - 1 of both builds, each once; a case without them (missing,
repeated or other repeat ids) is incomplete, has no verdict, and makes the exit status 1, as does
an empty timing directory. A comparison's direction comes from expected.txt and the file name
BASE-CAND-KIND-N.csv, never from the order of the rows. A verdict names the modes it covers.

Timings (OUTDIR/timing/BASE-CAND-KIND-N.csv, tools/bench_compare.py): per case the median of
the paired ratios CAND/BASE (samples of the same repeat index ran next to each other), a 90%
bootstrap interval of it and the number of pairs (no interval with fewer than 3 pairs). A size
counts as "faster" for a comparison when every mode's interval lies below 1, "slower" when
every mode's lies above it, and has no verdict when a mode has no interval. The A/A
comparison ("bf-bf2") gives the noise floor. The run is exploratory: a threshold for a CPU
needs these results confirmed near the boundary on other machines with the same MIDR.
"""

import argparse
import csv
import math
from pathlib import Path
import random
from statistics import median
import sys

COLUMNS = ("build", "precision", "backend", "kind", "operation", "n", "repeat",
           "iterations", "seconds", "ns_per_call", "checksum")
NEVER = 1 << 40  # the threshold of the breadth-first build
# the default thresholds of src/pffft_pass_config.h by Arm CPU class (other CPUs, A53/A55)
DEFAULT_BY_CLASS = {-1: 8 << 20, 0: 8 << 20, 1: 512 << 10}
MIN_SIZE, MAX_SIZE = 16, 1 << 22  # the sizes of bench_fft
MIN_PAIRS = 3
# the rows of one case in an fft_accuracy CSV, each exactly once
ROW_IDS = sorted((d, o) for d in ("forward", "backward") for o in ("ordered", "unordered"))
TRANSFORM_MODES = ("forward", "backward", "ordered-forward", "ordered-backward", "inplace-forward",
                   "inplace-backward", "inplace-ordered-forward", "inplace-ordered-backward")
OPERATIONS = ("forward", "backward", "ordered-forward", "ordered-backward", "inplace-forward",
              "inplace-backward", "inplace-ordered-forward", "inplace-ordered-backward", "reorder",
              "zconv", "pipeline")


def read_schedule(path):
    """{(kind, n): [rows]} of one fft_accuracy CSV, and its metadata."""
    meta, cases = {}, {}
    lines = path.read_text(encoding="utf-8").splitlines()
    if not lines or not lines[-1].startswith("# end "):
        raise ValueError(f"{path}: incomplete fft_accuracy output")
    body = []
    for line in lines:
        if line.startswith("#"):
            key, sep, value = line[1:].strip().partition("=")
            if sep:
                meta[key] = value
        else:
            body.append(line)
    for row in csv.DictReader(body):
        if row["backend"] == "auto":
            cases.setdefault((row["kind"], int(row["n"])), []).append(row)
    return meta, cases


def eligible(factors, lanes):
    """whether the plan can run depth first (cfft_df_top() with one top pass, 4 lanes): at
    least three passes, the first of radix 4"""
    f = factors.split("x")
    return lanes == 4 and len(f) >= 3 and f[0] == "4"


def check_schedules(out, labels, kinds, sizes):
    failures, lines = [], []
    for label in labels:
        path = out / "schedule" / f"{label}.csv"
        if not path.exists():
            failures.append(f"{label}: no schedule file")
            continue
        meta, cases = read_schedule(path)
        if label == "bf":
            threshold = NEVER
        elif label.startswith("df"):
            threshold = int(label[2:])
        else:
            recorded = meta.get("arm_class")
            if recorded not in ("-1", "0", "1"):
                failures.append(f"{label}: Arm class {recorded!r} not one of {sorted(DEFAULT_BY_CLASS)}")
                continue
            threshold = DEFAULT_BY_CLASS[int(recorded)]
        depth_first = []
        for kind in kinds:
            for n in sizes:
                rows = cases.get((kind, n))
                unit = 16 if kind == "complex" else 32
                if not rows:
                    if n % unit == 0 and valid(n // unit):
                        failures.append(f"{label}: {kind} {n} missing")
                    continue
                seen = sorted((row["direction"], row["order"]) for row in rows)
                if seen != ROW_IDS:
                    failures.append(f"{label}: {kind} {n}: rows {seen}, expected each of {ROW_IDS} once")
                for row in rows:
                    df, lanes = int(row["df"]), int(row["lanes"])
                    if lanes != 4:
                        failures.append(f"{label}: {kind} {n}: {lanes} lanes, the sweep needs 4")
                    if row["checks"]:
                        failures.append(f"{label}: {kind} {n} {row['direction']} {row['order']}: {row['checks']}")
                    if df and (kind == "real" or not eligible(row["factors"], lanes)):
                        failures.append(f"{label}: {kind} {n} ({row['factors']}) depth first")
                    if kind == "complex":
                        expected = eligible(row["factors"], lanes) and 8 * n >= threshold
                        if bool(df) != expected:
                            failures.append(f"{label}: complex {n} ({row['factors']}): df {df}, expected "
                                            f"{'> 0' if expected else '0'}")
                if kind == "complex" and int(rows[0]["df"]):
                    depth_first.append(f"{n} (x{rows[0]['lanes']})")
        lines.append(f"{label}: Arm class {meta.get('arm_class', 'not recorded')}, "
                     f"threshold {threshold} bytes, "
                     f"{meta.get('simd_arch')}, complex sizes depth first (lanes): "
                     f"{' '.join(depth_first) or 'none'}")
    return failures, lines


def valid(m):
    for p in (2, 3, 5):
        while m % p == 0:
            m //= p
    return m == 1


def paired(rows, base, cand, samples):
    """{(kind, operation, n): (ratios, problem)} of one comparison's rows, and the backends
    seen: the ratios of the repeats 0 .. samples - 1, each exactly once per build, or None and
    what is wrong with the case"""
    times, backends = {}, {}
    for row in rows:
        if not row["backend"].endswith("-x4"):
            raise ValueError(f"{row['build']}: {row['kind']} {row['n']} ran on {row['backend']}, the sweep needs 4 lanes")
        if row["build"] not in (base, cand):
            raise ValueError(f"{base}-{cand}: a row of build {row['build']!r}")
        key = (row["kind"], row["operation"], int(row["n"]))
        times.setdefault(key, {}).setdefault(row["build"], []).append((row["repeat"], float(row["ns_per_call"])))
        backends.setdefault(row["build"], set()).add(row["backend"])
    wanted = [str(r) for r in range(samples)]
    cases = {}
    for key, by_build in times.items():
        problem = None
        for build in (base, cand):
            ids = sorted((r for r, _ in by_build.get(build, [])), key=lambda r: (len(r), r))
            if ids != wanted:
                problem = f"{build} has repeats {ids or 'none'}, expected 0..{samples - 1} once each"
                break
        if problem:
            cases[key] = (None, problem)
        else:
            b, c = dict(by_build[base]), dict(by_build[cand])
            cases[key] = ([c[r] / b[r] for r in wanted], None)
    return cases, backends


def interval(rs, rng):
    boot = sorted(median(rng.choices(rs, k=len(rs))) for _ in range(1000))
    return boot[len(boot) // 20], boot[-1 - len(boot) // 20]


def read_timings(out, expected):
    """{(base, cand): rows} of the timing CSVs, each named BASE-CAND-KIND-N.csv after a
    comparison, kind and size of the run (which gives the direction, not the order of the rows);
    a file of anything else fails"""
    names = {}
    for base, cand in expected["comparisons"]:
        for kind in expected["kinds"]:
            for n in expected["sizes"]:
                names[f"{base}-{cand}-{kind}-{n}.csv"] = (base, cand, kind, n)
    groups = {pair: [] for pair in expected["comparisons"]}
    for path in sorted((out / "timing").glob("*.csv")):
        if path.name not in names:
            raise ValueError(f"{path}: not a comparison, kind and size of this run")
        base, cand, kind, n = names[path.name]
        with path.open(newline="", encoding="utf-8") as stream:
            rows = list(csv.DictReader(stream))
        if not rows or tuple(rows[0].keys()) != COLUMNS:
            raise ValueError(f"{path}: not a bench_compare CSV")
        if any(row["kind"] != kind or int(row["n"]) != n for row in rows):
            raise ValueError(f"{path}: rows of another kind or size")
        groups[(base, cand)].extend(rows)
    return groups


def timed_modes(ops):
    """the words for the modes a verdict covers"""
    if set(TRANSFORM_MODES) <= set(ops) and len(ops) == len(TRANSFORM_MODES):
        return "in all eight transform modes"
    return f"in the {len(ops)} timed mode{'s' if len(ops) != 1 else ''}: {', '.join(ops)}"


def report_timings(out, expected):
    """the report lines and the number of expected cases without all their samples: every
    comparison, kind, valid size and operation of the run must have the repeats 0 .. samples - 1
    of both builds, each once"""
    groups = read_timings(out, expected)
    rng = random.Random(1)
    lines, incomplete = [], 0
    modes = timed_modes(expected["operations"])
    for base, cand in expected["comparisons"]:
        cases, backends = paired(groups[(base, cand)], base, cand, expected["samples"])
        lines.append(f"\n== {cand} against {base} (median of paired ratios - 1, 90% interval, pairs of "
                     f"{expected['samples']}); backends {sorted(backends.get(base, []))} / "
                     f"{sorted(backends.get(cand, []))}")
        by_size, medians = {}, []
        for kind in expected["kinds"]:
            unit = 16 if kind == "complex" else 32
            for n in expected["sizes"]:
                if not (n % unit == 0 and valid(n // unit)):
                    continue
                for op in expected["operations"]:
                    rs, problem = cases.pop((kind, op, n), (None, "no rows"))
                    cell = by_size.setdefault((kind, n), [])
                    if rs is None:
                        incomplete += 1
                        cell.append("incomplete")
                        lines.append(f"{kind:7} {n:8} {op:25} incomplete: {problem}")
                        continue
                    r = median(rs)
                    medians.append(r)
                    if len(rs) < MIN_PAIRS:
                        cell.append(None)
                        lines.append(f"{kind:7} {n:8} {op:25} {100 * (r - 1):+7.1f}% (no interval: {len(rs)} pairs)")
                        continue
                    lo, hi = interval(rs, rng)
                    cell.append((lo, hi))
                    lines.append(f"{kind:7} {n:8} {op:25} {100 * (r - 1):+7.1f}% "
                                 f"[{100 * (lo - 1):+6.1f}, {100 * (hi - 1):+6.1f}] n={len(rs)}")
        if cases:
            raise ValueError(f"{cand} against {base}: cases the run did not ask for: {sorted(cases)}")
        if medians:
            g = math.exp(sum(math.log(r) for r in medians) / len(medians))
            lines.append(f"geometric mean over {len(medians)} complete cases: {100 * (g - 1):+.1f}%")
        if (base, cand) == ("bf", "bf2") and medians:
            dev = sorted(abs(r - 1) for r in medians)
            floor = dev[min(len(dev) - 1, int(0.95 * len(dev)))]
            lines.append(f"A/A floor (95th percentile of |median - 1|): {100 * floor:.1f}%")
        lines.append(f"per size, {modes}: faster = every interval below 0, slower = every one above 0")
        for (kind, n), cells in sorted(by_size.items()):
            if "incomplete" in cells:
                verdict = "incomplete (no verdict)"
            elif any(c is None for c in cells):
                verdict = f"no verdict (fewer than {MIN_PAIRS} pairs in a mode)"
            elif all(hi < 1 for _, hi in cells):
                verdict = f"faster {modes}"
            elif all(lo > 1 for lo, _ in cells):
                verdict = f"slower {modes}"
            else:
                verdict = f"mixed or within noise {modes}"
            lines.append(f"  {kind:7} {n:8} ({8 * n if kind == 'complex' else 4 * n:>9} bytes): {verdict}")
    lines.append("\nExploratory: confirm a crossover near the boundary on other machines of the same MIDR "
                 "before using it as a threshold.")
    return lines, incomplete


def read_expected(out):
    """the run's settings that tools/arm_bench.sh wrote to OUTDIR/expected.txt"""
    fields, comparisons = {}, []
    for line in (out / "expected.txt").read_text(encoding="utf-8").splitlines():
        key, _, value = line.partition(" ")
        if key == "comparison":
            pair = tuple(value.split())
            if len(pair) != 2 or pair in comparisons:
                raise ValueError(f"expected.txt: bad comparison {value!r}")
            comparisons.append(pair)
        elif key in fields or key not in ("min_bytes", "kinds", "sizes", "operations", "samples", "default"):
            raise ValueError(f"expected.txt: unexpected line {line!r}")
        else:
            fields[key] = value.split()
    if set(fields) != {"min_bytes", "kinds", "sizes", "operations", "samples", "default"} or not comparisons:
        raise ValueError("expected.txt: incomplete")
    expected = {
        "min_bytes": [int(v) for v in fields["min_bytes"]],
        "kinds": fields["kinds"],
        "sizes": [int(v) for v in fields["sizes"]],
        "operations": fields["operations"],
        "samples": int(fields["samples"][0]),
        "default": fields["default"] == ["1"],
        "comparisons": comparisons,
    }
    if (any(not MIN_SIZE <= n <= MAX_SIZE for n in expected["sizes"]) or any(v < 0 for v in expected["min_bytes"])
            or not set(expected["kinds"]) <= {"complex", "real"} or not set(expected["operations"]) <= set(OPERATIONS)
            or not 1 <= expected["samples"] <= 20 or not expected["kinds"] or not expected["operations"]):
        raise ValueError("expected.txt: values out of range")
    return expected


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out", type=Path, help="the output directory of tools/arm_bench.sh")
    args = parser.parse_args()
    expected = read_expected(args.out)
    labels = ["bf"] + [f"df{v}" for v in expected["min_bytes"]] + (["default"] if expected["default"] else [])
    failures, lines = check_schedules(args.out, labels, expected["kinds"], expected["sizes"])
    print("== schedules")
    print("\n".join(lines))
    for failure in failures:
        print(f"FAIL {failure}")
    if not any((args.out / "timing").glob("*.csv")):
        failures.append("no timing files")
        print("FAIL no timing files")
    else:
        timing_lines, incomplete = report_timings(args.out, expected)
        print("\n".join(timing_lines))
        if incomplete:
            failures.append(f"{incomplete} incomplete cases")
            print(f"FAIL {incomplete} cases lack exactly one row per expected repeat (0 .. "
                  f"{expected['samples'] - 1}) per build")
    return 1 if failures else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError) as error:
        sys.exit(f"arm_bench_report.py: {error}")
