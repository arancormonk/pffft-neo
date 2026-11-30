#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""Time two FFT benchmark executables on the same host and compare per-case medians.

With --pads, each build is timed at every code layout of its family (bench_fft
and the bench_fft-padN variants of a tree configured with
-DPFFFT_BENCH_PADS=ON, checked by link_map.py), and each case reports whether
the two builds' ranges over their layouts overlap.
"""

import argparse
import csv
import gzip
import itertools
import math
from pathlib import Path
import random
from statistics import median
import subprocess
import sys

import link_map
from wide_size_table import AUXILIARY, GATED

COLUMNS = ("build", "precision", "backend", "kind", "operation", "n", "repeat",
           "iterations", "seconds", "ns_per_call", "checksum")
PAD_COLUMNS = COLUMNS[:1] + ("pad", "code_shift") + COLUMNS[1:]
OPERATIONS = GATED + AUXILIARY
LEGEND = ("band: how much slower a build's slowest pad is than its fastest. slower / faster: the\n"
          "candidate is slower / faster at every pad than the baseline at any pad; overlap: the two\n"
          "ranges overlap (which does not mean equal). The pads move the library's code by the\n"
          "shifts and the static data as printed above; they do not move the driver's code or\n"
          "change the heap allocations, and the driver can lie elsewhere in each build.")


def sample(executable, label, kind, operation, size, seconds, repeat):
    # A fresh process gives each build the same allocation and warmup sequence.
    result = subprocess.run([str(executable), kind, operation, str(size), "1", str(seconds)],
                            check=True, stdout=subprocess.PIPE, text=True)
    rows = list(csv.reader(result.stdout.splitlines()))
    if len(rows) != 1 or len(rows[0]) != len(COLUMNS) - 1:
        raise ValueError(f"{executable}: unexpected benchmark output")
    row = dict(zip(COLUMNS, [label] + rows[0]))
    timing = float(row["ns_per_call"])
    if ((row["precision"], row["kind"], row["operation"], int(row["n"])) != ("float", kind, operation, size)
            or not row["backend"] or not math.isfinite(timing) or timing <= 0):
        raise ValueError(f"{executable}: invalid measurement {row}")
    row["repeat"] = repeat
    return row


def pad_order(pads, index, repeat):
    """[(pad, baseline_first)] for one repeat of case `index`.

    Half of the pads, fixed per case, have the baseline first on even repeats and
    the candidate first on odd ones, the other half the other way round; the
    order of the pairs is shuffled per case and repeat."""
    first = set(random.Random(f"case {index}").sample(pads, len(pads) // 2))
    order = list(pads)
    random.Random(f"case {index} repeat {repeat}").shuffle(order)
    return [(pad, (pad in first) == (repeat % 2 == 0)) for pad in order]


def check_layouts(builds):
    """{label: {pad: Layout}} of both builds' families; prints what the pads move."""
    families = {}
    mains = []
    for label, executable in builds:
        layouts = link_map.check_family(str(executable))
        families[label] = {layout.pad: layout for layout in layouts}
        shifts = [layout.code_shift for layout in layouts]
        offsets = len({shift % 64 for shift in shifts})
        print(f"{label}: {executable}: pads {' '.join(str(p) for p in families[label])}; "
              f"library code moved by {' '.join(f'{s:+d}' for s in shifts)} bytes "
              f"({offsets} offset{'s' if offsets != 1 else ''} modulo 64)")
        if offsets == 1:
            print(f"{label}: all shifts of this build's library share one offset modulo 64: "
                  "the pads vary only higher address bits")
        # Sections that moved the same way at every pad share a line.
        moved = [dict(layout.moved) for layout in layouts]
        groups = {}
        for name in dict.fromkeys(name for m in moved for name in m):
            groups.setdefault(tuple(m.get(name, 0) for m in moved), []).append(name)
        for vector, names in groups.items():
            print(f"{label}: static data moved by {' '.join(f'{s:+d}' for s in vector)} bytes: {' '.join(names)}")
        if not groups:
            print(f"{label}: static data did not move")
        mains.append(layouts[0].main)
    pads = [list(f) for f in families.values()]
    if pads[0] != pads[1]:
        raise ValueError(f"the two builds have different pads: {pads[0]} and {pads[1]}")
    print(f"main at offset {mains[0] % 4096:#x} / {mains[1] % 4096:#x} modulo 4096 in the two builds"
          + ("" if mains[0] % 4096 == mains[1] % 4096 else
             " (the drivers lie at different addresses; the pads do not cover that)"))
    return families


def verdict(baseline, candidate):
    """'slower', 'faster' or 'overlap' from the per-pad medians of two builds."""
    if min(candidate) > max(baseline):
        return "slower"
    if max(candidate) < min(baseline):
        return "faster"
    return "overlap"


def run_pads(args, builds, cases):
    families = check_layouts(builds)
    labels = [label for label, _ in builds]
    pads = list(families[labels[0]])
    rows, counts = [], {"slower": 0, "faster": 0, "overlap": 0}
    print("kind       size  operation                   baseline ns   candidate ns     change"
          "  base band  cand band  verdict  backends", flush=True)
    for index, (kind, size, operation) in enumerate(cases):
        times = {(label, pad): [] for label in labels for pad in pads}
        backends = {}
        for repeat in range(args.samples):
            for pad, baseline_first in pad_order(pads, index, repeat):
                for label in (labels if baseline_first else labels[::-1]):
                    layout = families[label][pad]
                    row = sample(layout.path, label, kind, operation, size, args.seconds, repeat)
                    if backends.setdefault(label, row["backend"]) != row["backend"]:
                        raise ValueError(f"{label}: backend changed during {kind} {size} {operation}")
                    row.update(pad=pad, code_shift=layout.code_shift)
                    rows.append(row)
                    times[label, pad].append(float(row["ns_per_call"]))
        per_pad = {label: [median(times[label, pad]) for pad in pads] for label in labels}
        middle = {label: median(per_pad[label]) for label in labels}
        band = {label: max(per_pad[label]) / min(per_pad[label]) - 1 for label in labels}
        result = verdict(*(per_pad[label] for label in labels))
        counts[result] += 1
        baseline, candidate = (middle[label] for label in labels)
        print(f"{kind:7} {size:7}  {operation:25} {baseline:11.2f} {candidate:14.2f} "
              f"{100 * (candidate / baseline - 1):+9.2f}%  {100 * band[labels[0]]:8.1f}% "
              f"{100 * band[labels[1]]:8.1f}%  {result:8} "
              f"{backends[labels[0]]} / {backends[labels[1]]}", flush=True)
    print(LEGEND)
    print(", ".join(f"{name} {count}" for name, count in counts.items()))
    return rows, PAD_COLUMNS


def run_plain(args, builds, cases):
    rows = []
    print("kind       size  operation                   baseline ns   candidate ns     change  backends", flush=True)
    for index, (kind, size, operation) in enumerate(cases):
        times = {label: [] for label, _ in builds}
        backends = {}
        for repeat in range(args.samples):
            # Alternate which build goes first to spread clock and temperature drift.
            order = builds if (index + repeat) % 2 == 0 else reversed(builds)
            for label, executable in order:
                row = sample(executable, label, kind, operation, size, args.seconds, repeat)
                if backends.setdefault(label, row["backend"]) != row["backend"]:
                    raise ValueError(f"{label}: backend changed during {kind} {size} {operation}")
                rows.append(row)
                times[label].append(float(row["ns_per_call"]))
        baseline, candidate = (median(times[label]) for label in args.labels)
        print(f"{kind:7} {size:7}  {operation:25} {baseline:11.2f} {candidate:14.2f} "
              f"{100 * (candidate / baseline - 1):+9.2f}%  "
              f"{backends[args.labels[0]]} / {backends[args.labels[1]]}", flush=True)
    return rows, COLUMNS


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--output", required=True, type=Path, help="new raw sample CSV or CSV.gz")
    parser.add_argument("--sizes", nargs="+", type=int, default=[96, 320, 1024])
    parser.add_argument("--kinds", nargs="+", choices=["real", "complex"], default=["real", "complex"])
    parser.add_argument("--operations", nargs="+", choices=OPERATIONS + ["all"], default=["forward", "pipeline"])
    parser.add_argument("--samples", type=int, default=5, help="paired measurements per case (default 5)")
    parser.add_argument("--seconds", type=float, default=0.05, help="target time per measurement (default 0.05)")
    parser.add_argument("--labels", nargs=2, default=["baseline", "candidate"], metavar=("BASE", "CAND"))
    parser.add_argument("--pads", action="store_true",
                        help="time every pad of both builds' layout families (see README); the "
                             "layout check trusts that the executables and linker maps are those "
                             "the build wrote, not copied or edited by hand")
    args = parser.parse_args(argv)
    if not 0 < args.seconds <= 60 or args.samples < 1 or any(not 1 <= n <= 2**26 for n in args.sizes):
        parser.error("expected 0 < seconds <= 60, positive samples and sizes in [1, 2^26]")
    if len(set(args.labels)) != 2 or not all(args.labels):
        parser.error("build labels must be distinct and nonempty")
    if args.output.exists() or not args.output.parent.is_dir():
        parser.error("--output must be a new file in an existing directory")
    operations = OPERATIONS if "all" in args.operations else args.operations
    builds = list(zip(args.labels, (args.baseline.resolve(), args.candidate.resolve())))
    cases = itertools.product(dict.fromkeys(args.kinds), dict.fromkeys(args.sizes), dict.fromkeys(operations))
    rows, columns = (run_pads if args.pads else run_plain)(args, builds, cases)
    opener = gzip.open if args.output.suffix == ".gz" else open
    with opener(args.output, "xt", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=columns)
        writer.writeheader()
        writer.writerows(rows)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
