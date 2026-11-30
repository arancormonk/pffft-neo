#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""Report of a tools/arm_bench.sh run: the schedule checks and the paired timings.

Schedules (OUTDIR/schedule/LABEL.csv, fft_accuracy --backends auto): every requested case
must be there with four lanes; real transforms and plans that cannot run depth first never
do; a build "bf" never, a build "dfV" exactly from V bytes per buffer on, and the default build
from the threshold of the Arm CPU class it recorded (PFFFT_ARM_CLASS_*, or -1 for a build without
the probe, which takes the threshold of other CPUs: the defaults of src/pffft_pass_config.h, as
that build has no overrides). A default build without that record, or with another value,
fails. A plan
can run depth first as cfft_df_top() decides with four lanes: at least three passes, the first
of radix 4. A failed check makes the exit status 1.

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
                if len(rows) != 4:
                    failures.append(f"{label}: {kind} {n}: {len(rows)} rows, expected 4")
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


def paired(rows, base, cand):
    """{(kind, operation, n): [ratios]} of matched repeats, and the backends seen"""
    times, backends = {}, {}
    for row in rows:
        if not row["backend"].endswith("-x4"):
            raise ValueError(f"{row['build']}: {row['kind']} {row['n']} ran on {row['backend']}, the sweep needs 4 lanes")
        key = (row["kind"], row["operation"], int(row["n"]))
        times.setdefault(key, {}).setdefault(row["build"], {})[row["repeat"]] = float(row["ns_per_call"])
        backends.setdefault(row["build"], set()).add(row["backend"])
    ratios = {}
    for key, by_build in times.items():
        b, c = by_build.get(base, {}), by_build.get(cand, {})
        ratios[key] = [c[r] / b[r] for r in b if r in c]
    return ratios, backends


def interval(rs, rng):
    boot = sorted(median(rng.choices(rs, k=len(rs))) for _ in range(1000))
    return boot[len(boot) // 20], boot[-1 - len(boot) // 20]


def report_timings(out):
    groups = {}
    for path in sorted((out / "timing").glob("*.csv")):
        with path.open(newline="", encoding="utf-8") as stream:
            rows = list(csv.DictReader(stream))
        if not rows or tuple(rows[0].keys()) != COLUMNS:
            raise ValueError(f"{path}: not a bench_compare CSV")
        labels = list(dict.fromkeys(row["build"] for row in rows))
        if len(labels) != 2:
            raise ValueError(f"{path}: expected two builds, found {labels}")
        groups.setdefault(tuple(labels), []).extend(rows)
    rng = random.Random(1)
    floor = None
    lines = []
    for (base, cand), rows in groups.items():
        ratios, backends = paired(rows, base, cand)
        lines.append(f"\n== {cand} against {base} (median of paired ratios - 1, 90% interval, pairs); "
                     f"backends {sorted(backends.get(base, []))} / {sorted(backends.get(cand, []))}")
        by_size = {}
        medians = []
        for key in sorted(ratios, key=lambda k: (k[0], k[2], k[1])):
            rs = ratios[key]
            if not rs:
                lines.append(f"{key[0]:7} {key[2]:8} {key[1]:25} no pairs")
                by_size.setdefault(key[::2], []).append(None)
                continue
            r = median(rs)
            medians.append(r)
            if len(rs) < MIN_PAIRS:
                by_size.setdefault(key[::2], []).append(None)
                lines.append(f"{key[0]:7} {key[2]:8} {key[1]:25} {100 * (r - 1):+7.1f}% "
                             f"(no interval: {len(rs)} pairs) n={len(rs)}")
                continue
            lo, hi = interval(rs, rng)
            by_size.setdefault(key[::2], []).append((lo, hi))
            lines.append(f"{key[0]:7} {key[2]:8} {key[1]:25} {100 * (r - 1):+7.1f}% "
                         f"[{100 * (lo - 1):+6.1f}, {100 * (hi - 1):+6.1f}] n={len(rs)}")
        if medians:
            g = math.exp(sum(math.log(r) for r in medians) / len(medians))
            lines.append(f"geometric mean over {len(medians)} cases: {100 * (g - 1):+.1f}%")
        if (base, cand) == ("bf", "bf2") and medians:
            dev = sorted(abs(r - 1) for r in medians)
            floor = dev[min(len(dev) - 1, int(0.95 * len(dev)))]
            lines.append(f"A/A floor (95th percentile of |median - 1|): {100 * floor:.1f}%")
        lines.append("per size: faster = every mode's interval below 0, slower = every mode's above 0")
        for (kind, n), cells in sorted(by_size.items()):
            if any(c is None for c in cells):
                verdict = f"no verdict (fewer than {MIN_PAIRS} pairs in a mode)"
            elif all(hi < 1 for _, hi in cells):
                verdict = "faster"
            elif all(lo > 1 for lo, _ in cells):
                verdict = "slower"
            else:
                verdict = "mixed or within noise"
            lines.append(f"  {kind:7} {n:8} ({8 * n if kind == 'complex' else 4 * n:>9} bytes): {verdict}")
    lines.append("\nExploratory: confirm a crossover near the boundary on other machines of the same MIDR "
                 "before using it as a threshold.")
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out", type=Path)
    parser.add_argument("--min-bytes", nargs="+", type=int, required=True)
    parser.add_argument("--kinds", nargs="+", choices=["complex", "real"], required=True)
    parser.add_argument("--sizes", nargs="+", type=int, required=True)
    args = parser.parse_args()
    if any(not MIN_SIZE <= n <= MAX_SIZE for n in args.sizes) or any(v < 0 for v in args.min_bytes):
        parser.error(f"sizes must lie in [{MIN_SIZE}, {MAX_SIZE}], thresholds must not be negative")
    labels = ["bf"] + [f"df{v}" for v in args.min_bytes]
    if (args.out / "schedule" / "default.csv").exists():
        labels.append("default")
    failures, lines = check_schedules(args.out, labels, args.kinds, args.sizes)
    print("== schedules")
    print("\n".join(lines))
    for failure in failures:
        print(f"FAIL {failure}")
    print("\n".join(report_timings(args.out)))
    return 1 if failures else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError) as error:
        sys.exit(f"arm_bench_report.py: {error}")
