#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""Derive the sizes at which pffft_new_setup() picks the 8-lane AVX2 backend.

Reads bench_compare.py or fork run_matrix.py CSVs, one per independent sweep,
each comparing, within one default build, bench_fft's BACKEND 'native' (label
'native4': what pffft_new_setup() runs where a table says 4 lanes, with the
4-lane FMA transforms, prefetching and the CPU vendor's schedules) with
BACKEND 'w8' (label 'wide'): bench_compare.py BUILD BUILD --backend native w8
--labels native4 wide --operations all. A build with
PFFFT_ENABLE_WIDE_DISPATCH=OFF is no baseline: it lacks those 4-lane choices.
A sweep's real and complex runs go into one file. A transform type and size
is enabled only if, in every sweep:

  * each of the eight transform modes and the FFT-multiply-IFFT pipeline is
    at least 1.10x as fast in the median, with the interquartile ranges of
    the two builds' samples not overlapping;
  * zreorder is not slower beyond noise (median >= 0.97x), or it pays off
    next to a transform: with each of the four unordered ones (forward or
    backward, in place or not) the two together are at least 1.10x as fast;
  * a convolution of many products is not slower: an unordered forward
    transform, 32 calls of zconvolve and a backward transform together (at
    least 1.00x, each transform in place or not). With more calls for each
    pair of transforms it may be, by no more than zconvolve alone is.

What several operations take together is the sum of their medians, not a time
of its own. The sweeps time zreorder to the ordered layout only; that time
stands for the way back as well.

That is the table for the measured CPUs. The table for the inferred CPUs
(see src/pffft_cpu_x86.h) uses 1.25x instead of 1.10x for the modes and the
pipeline, to leave a margin for microarchitectural differences, in every
sweep of every group. It has
real sizes only: complex transforms of the CPUs that were not measured go by
the rule of src/pffft_wide_select.h.

Every sample must be a finite positive time, every 'native4' sample must
come from the 4-lane backend and all 'wide' samples of a case from the same
backend. Sizes the 8-lane backend does not support (samples labelled -x4
in the wide build), sizes with fewer than 3 samples per build and case and
sizes missing from any sweep are not enabled.

Each measured CPU group (see pffft_x86_wide_class()) has its own table,
from all of its sweeps (different models and systems of one
microarchitecture: a size must pass on each).

--veto GROUP FAMILY=PADS.csv... checks the sizes of GROUP's table that pass
narrowly or unsteadily against code layout. Such a size needs confirmation if,
in any of the group's sweeps, a gated mode is below 1.20x in the median or
any 'wide' sample of it is slower than the fastest 'native4' one, or
zreorder or zconvolve is below 1.00x. Each FAMILY, gcc and clang (both required: a
compiler's build), gives a bench_compare.py --pads run of one default build
against itself with --backend native w8 --labels native4 wide --operations
all: exactly the sizes that need confirmation, each with all eleven
operations, both labels, the same 8 pads at 8 distinct code shifts (one shift
per pad in every row) and the same number (at least 3) of distinct repeats
everywhere; anything missing or extra, or a size with the same timings
in both families (in any order), stops the tool. Per family, operation and label the medians of each
pad are taken; a size is vetoed if a gated mode is not 'faster' over the
pads (pad_verdict.verdict()), or if zreorder or zconvolve fails its rule
above at one pad. Of the sizes that need confirmation, those that --min-size
takes out of the group's table and that do not pass for the inferred one may
do without pads. A
vetoed size leaves the group's table and the inferred table (unless
--keep-inferred names it for that group); the pads never add a size.

--again GROUP SWEEP.csv... judges the sizes that these sweeps have by them
alone, for GROUP's table: sizes measured again after the code or its 4-lane
choices have changed. GROUP's own sweeps still judge its other sizes, and all
of them for the inferred table. Not together with --veto for the same group:
confirm sizes that pass narrowly at other code layouts before giving them.

--keep-inferred GROUP real:N... judges those sizes for the inferred table
without GROUP's sweeps and pads: for sizes whose removal from the inferred
table would cost accuracy beyond the tolerance of tools/accuracy_compare.py.

--min-size GROUP KIND=N|none... keeps only GROUP's sizes from N points of
that kind (none: no sizes of it), applied last, to the group's table only (not
the inferred one): for CPUs where a transform run alone after other work pays
a fixed cost for starting 256-bit code that back-to-back sweeps do not see.

--leave-out GROUP KIND:N... keeps these sizes, which pass, out of GROUP's
table (not of the inferred one) for a reason that timings do not show: 8 lanes
are less accurate there than a new default may be (tools/accuracy_compare.py).
Applied last: with --veto such a size still needs its pads, to pass at all.

usage: wide_size_table.py --output src/pffft_wide_sizes.h
                          --group zen3 SWEEP.csv[.gz]... [--group zen4 SWEEP...]...
                          [--veto GROUP FAMILY=PADS.csv[.gz]...]...
                          [--again GROUP SWEEP.csv[.gz]...]...
                          [--keep-inferred GROUP real:N...]...
                          [--min-size GROUP KIND=N|none...]...
                          [--leave-out GROUP KIND:N...]...
       wide_size_table.py --report SWEEP.csv[.gz]...
       wide_size_table.py --self-test
"""
import argparse
import collections
import csv
import gzip
import math
import os
import statistics
import textwrap

from pad_verdict import verdict

GATED = ["forward", "backward", "ordered-forward", "ordered-backward",
         "inplace-forward", "inplace-backward", "inplace-ordered-forward",
         "inplace-ordered-backward", "pipeline"]
AUXILIARY = ["reorder", "zconv"]
MIN_SPEEDUP = 1.10
MIN_SPEEDUP_INFERRED = 1.25
MIN_REORDER = 0.97
PRODUCTS = 32
# sizes of a group's table that its pads must confirm (--veto)
CONFIRM_SPEEDUP = 1.20
CONFIRM_AUXILIARY = 1.00
PADS = 8
VETO_FAMILIES = ("clang", "gcc")


def read_sweep(path):
    """{(kind, n, operation, build): [(ns_per_call, backend), ...]}"""
    opener = gzip.open if path.endswith(".gz") else open
    samples = collections.defaultdict(list)
    with opener(path, "rt", newline="") as f:
        reader = csv.DictReader(f)
        if "pad" in (reader.fieldnames or ()):
            # Pooling the pads of a bench_compare.py --pads run would change what
            # the qualification rule measures.
            raise SystemExit(f"{path}: a --pads comparison; use a plain bench_compare.py run")
        for row in reader:
            if row["precision"] != "float":
                continue
            key = (row["kind"], int(row["n"]), row["operation"], row["build"])
            samples[key].append((float(row["ns_per_call"]), row["backend"]))
    return samples


def quartiles(values):
    q = statistics.quantiles(values, n=4, method="inclusive")
    return q[0], q[2]


def auxiliary_loss(time):
    """why zreorder or zconvolve keeps a size on 4 lanes, or None; time(op, build): an operation's median in one sweep
    or at one pad"""
    def ratio(*steps):
        """how many times as fast 8 lanes run these [(operation, times)] one after the other (rounded: a sum of decimal
        times that meets a limit must not miss it by its last bit)"""
        return round(sum(count * time(op, "native4") for op, count in steps)
                     / sum(count * time(op, "wide") for op, count in steps), 9)

    alone = ratio(("reorder", 1))
    if alone < MIN_REORDER:
        pair = min(ratio((op, 1), ("reorder", 1))
                   for op in ("forward", "backward", "inplace-forward", "inplace-backward"))
        if pair < MIN_SPEEDUP:
            return f"reorder {alone:.3f}x, with a transform {pair:.3f}x"
    block = min(ratio((forward, 1), ("zconv", PRODUCTS), (backward, 1))
                for forward in ("forward", "inplace-forward") for backward in ("backward", "inplace-backward"))
    return f"{PRODUCTS} zconv with two transforms {block:.3f}x" if block < 1.0 else None


def judge(samples, kind, n, min_speedup=MIN_SPEEDUP):
    """(passed, reason) for one sweep"""
    worst = None
    for op in GATED + AUXILIARY:
        narrow = samples.get((kind, n, op, "native4"), [])
        wide = samples.get((kind, n, op, "wide"), [])
        if len(narrow) < 3 or len(wide) < 3:
            return False, f"{op} not measured (at least 3 samples per build)"
        times = [t for t, _ in narrow + wide]
        if not all(math.isfinite(t) and t > 0 for t in times):
            return False, f"{op} invalid timing"
        if not all(b.endswith("-x4") for _, b in narrow):
            return False, f"{op} baseline not 4-lane"
        lanes = {b for _, b in wide}
        if len(lanes) != 1:
            return False, f"{op} mixed backends in the 8-lane build"
        if not lanes.pop().endswith("-x8"):
            return False, "not supported by the 8-lane backend"
        if op in GATED:
            narrow, wide = [t for t, _ in narrow], [t for t, _ in wide]
            ratio = statistics.median(narrow) / statistics.median(wide)
            if not ratio >= min_speedup:
                return False, f"{op} {ratio:.3f}x"
            if not quartiles(wide)[1] < quartiles(narrow)[0]:
                return False, f"{op} interquartile ranges overlap"
            worst = ratio if worst is None else min(worst, ratio)
    loss = auxiliary_loss(lambda op, build: statistics.median(t for t, _ in samples[(kind, n, op, build)]))
    return (False, loss) if loss else (True, f"slowest mode {worst:.3f}x")


def tables(paths, sweeps=None, inferred_sweeps=None):
    """(enabled, inferred real sizes, report lines) from one group's sweeps;
    inferred_sweeps(n), if given, names the sweeps the inferred table judges a
    real size by (default: all)"""
    sweeps = sweeps if sweeps is not None else [read_sweep(p) for p in paths]
    sizes = sorted({(k[0], k[1]) for s in sweeps for k in s})
    enabled = {"complex": [], "real": []}
    inferred = []
    lines = []
    for kind, n in sizes:
        verdicts = [judge(s, kind, n) for s in sweeps]
        ok = all(v[0] for v in verdicts)
        judged = inferred_sweeps(n) if inferred_sweeps else sweeps
        ok_inferred = (kind == "real" and bool(judged)
                       and all(judge(s, kind, n, MIN_SPEEDUP_INFERRED)[0] for s in judged))
        if ok:
            enabled[kind].append(n)
        if ok_inferred:
            inferred.append(n)
        tag = ("on " if ok else "off") + ("+inf" if ok_inferred else "    ")
        lines.append(f"{kind:7} {n:8} {tag}  " + "; ".join(v[1] for v in verdicts))
    return enabled, inferred, lines


def confirmation(sweeps, kind, n):
    """why an enabled size needs its pads to confirm it, or None"""
    for s in sweeps:
        for op in GATED + AUXILIARY:
            narrow = [t for t, _ in s[(kind, n, op, "native4")]]
            wide = [t for t, _ in s[(kind, n, op, "wide")]]
            ratio = statistics.median(narrow) / statistics.median(wide)
            if op in GATED:
                if ratio < CONFIRM_SPEEDUP:
                    return f"{op} {ratio:.3f}x"
                if max(wide) > min(narrow):
                    return f"{op} unsteady"
            elif ratio < CONFIRM_AUXILIARY:
                return f"{op} {ratio:.3f}x"
    return None


def read_pads(path):
    """{(kind, n, operation, build, pad): [(repeat, ns_per_call, backend, code_shift)]}"""
    opener = gzip.open if path.endswith(".gz") else open
    rows = collections.defaultdict(list)
    with opener(path, "rt", newline="") as f:
        reader = csv.DictReader(f)
        if "pad" not in (reader.fieldnames or ()):
            raise SystemExit(f"{path}: not a --pads comparison")
        for row in reader:
            if row["precision"] != "float":
                raise SystemExit(f"{path}: a {row['precision']} row")
            key = (row["kind"], int(row["n"]), row["operation"], row["build"], int(row["pad"]))
            repeat, shift = row["repeat"], row["code_shift"]
            if not repeat.isdigit() or not shift.lstrip("-").isdigit() or not shift.lstrip("-"):
                raise SystemExit(f"{path}: repeat {repeat!r} or code shift {shift!r} is not an integer")
            rows[key].append((int(repeat), float(row["ns_per_call"]), row["backend"], int(shift)))
    return rows


def check_pads(name, rows, required):
    """raises SystemExit unless the rows of family `name` cover exactly the
    required sizes, completely and consistently"""
    sizes = {(k[0], k[1]) for k in rows}
    if sizes != set(required):
        missing = sorted(set(required) - sizes)
        extra = sorted(sizes - set(required))
        raise SystemExit(f"veto family {name}: sizes missing {missing}, not needed {extra}")
    pads = {k[4] for k in rows}
    if len(pads) != PADS:
        raise SystemExit(f"veto family {name}: {len(pads)} pads, not {PADS}")
    shifts = {pad: {s[3] for k, v in rows.items() if k[4] == pad for s in v} for pad in pads}
    if any(len(s) != 1 for s in shifts.values()) or len({s.pop() for s in shifts.values()}) != PADS:
        raise SystemExit(f"veto family {name}: the pads need one code shift each, {PADS} distinct ones")
    counts = set()
    for kind, n in required:
        for op in GATED + AUXILIARY:
            for build, lanes in (("native4", "-x4"), ("wide", "-x8")):
                for pad in pads:
                    samples = rows.get((kind, n, op, build, pad), [])
                    repeats = {s[0] for s in samples}
                    if len(samples) < 3 or len(repeats) != len(samples):
                        raise SystemExit(f"veto family {name}: {kind} {n} {op} {build} pad {pad}: "
                                         f"{len(samples)} samples, {len(repeats)} distinct repeats")
                    if not all(math.isfinite(s[1]) and s[1] > 0 for s in samples):
                        raise SystemExit(f"veto family {name}: {kind} {n} {op} {build}: invalid timing")
                    if not all(s[2].endswith(lanes) for s in samples):
                        raise SystemExit(f"veto family {name}: {kind} {n} {op} {build}: not on {lanes[1:]} lanes")
                    counts.add(len(samples))
                backends = {s[2] for pad in pads for s in rows.get((kind, n, op, build, pad), [])}
                if len(backends) != 1:
                    raise SystemExit(f"veto family {name}: {kind} {n} {op} {build}: backends {sorted(backends)}")
    if len(counts) != 1 or len(rows) != len(required) * len(GATED + AUXILIARY) * 2 * PADS:
        raise SystemExit(f"veto family {name}: uneven repeats {sorted(counts)} or extra operations")


def pad_veto(rows, kind, n):
    """why one family's pads veto a size, or None"""
    pads = sorted({k[4] for k in rows})

    def median(op, build, pad):
        return statistics.median(s[1] for s in rows[(kind, n, op, build, pad)])

    for op in GATED:
        result = verdict([median(op, "native4", p) for p in pads], [median(op, "wide", p) for p in pads])
        if result != "faster":
            return f"{op} {result}"
    return next(filter(None, (auxiliary_loss(lambda op, build, p=p: median(op, build, p)) for p in pads)), None)


def vetoes(sweeps, enabled, families, counts=lambda kind, n: True):
    """({(kind, n): reason}, report lines) for a group's enabled sizes from
    families [(name, path)] of pads runs; counts(kind, n): whether a table can
    take the size (the others need no pads)"""
    unsure = sorted((kind, n) for kind in enabled for n in enabled[kind] if confirmation(sweeps, kind, n))
    names = [name for name, _ in families]
    if not families or len(set(names)) != len(names):
        raise SystemExit("--veto needs families with distinct names")
    if sorted(names) != sorted(VETO_FAMILIES):
        raise SystemExit(f"--veto needs the families {', '.join(VETO_FAMILIES)}, got {', '.join(names)}")
    loaded, seen = [], {}
    runs = [(name, read_pads(path)) for name, path in families]
    given = {(k[0], k[1]) for _, rows in runs for k in rows}
    required = [size for size in unsure if counts(*size) or size in given]
    for name, rows in runs:
        check_pads(name, rows, required)
        # per size, the multiset of all its timings (every operation, build and pad): no size may
        # carry the same measurements in two families, whatever the order of the rows
        for kind, n in required:
            content = (kind, n, tuple(sorted(s[1] for k, v in rows.items() if k[:2] == (kind, n) for s in v)))
            if content in seen:
                raise SystemExit(f"veto families {seen[content]} and {name} have the same timings for {kind} {n}")
            seen[content] = name
        loaded.append((name, rows))
    result, lines = {}, []
    for kind, n in required:
        reasons = [(name, pad_veto(rows, kind, n)) for name, rows in loaded]
        bad = [f"{name}: {why}" for name, why in reasons if why]
        if bad:
            result[(kind, n)] = "; ".join(bad)
        lines.append(f"{kind:7} {n:8} {'vetoed' if bad else 'confirmed'}  needs confirmation: "
                     f"{confirmation(sweeps, kind, n)}" + (f"; {result[(kind, n)]}" if bad else ""))
    return result, lines


def parse_sizes(words, *kinds):
    """[(kind, n)] from KIND:N words of these kinds"""
    sizes = []
    for word in words:
        kind, sep, n = word.partition(":")
        if kind not in kinds or not sep or not n.isdigit():
            raise SystemExit(f"not {' or '.join(k + ':N' for k in kinds)}: {word}")
        sizes.append((kind, int(n)))
    return sizes


def survives(cut, kind, n):
    """whether --min-size (parse_cut()) keeps a size"""
    return kind not in cut or (cut[kind] is not None and n >= cut[kind])


def parse_cut(words):
    """{kind: smallest size or None (no sizes)} from KIND=N|none words"""
    cut = {}
    for word in words:
        kind, sep, value = word.partition("=")
        if kind not in ("real", "complex") or not sep or kind in cut or not (value == "none" or value.isdigit()):
            raise SystemExit(f"--min-size: not KIND=N or KIND=none, or a kind twice: {word}")
        cut[kind] = None if value == "none" else int(value)
    return cut


def write_header(path, groups, inferred, notes=(), again=False):
    """groups: [(name, source paths, enabled)]; inferred: the real sizes;
    again: whether a group has sizes that later sweeps judged (--again)"""
    with open(path, "w") as out:
        out.write("// SPDX-License-Identifier: GPL-2.0-or-later\n"
                  "/*\n"
                  " * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>\n"
                  " */\n\n")
        out.write("/* Generated by tools/wide_size_table.py from\n")
        for name, sources, _ in groups:
            text = f"{name}: " + ", ".join(os.path.basename(p) for p in sources)
            out.write("\n".join(textwrap.wrap(text, 74, initial_indent="   ", subsequent_indent="     ",
                                             break_on_hyphens=False))
                      + "\n")
        for text in notes:
            out.write("\n".join(textwrap.wrap(text, 74, initial_indent="   ", subsequent_indent="     ",
                                             break_on_hyphens=False))
                      + "\n")
        out.write("\n   Sizes at which pffft_new_setup() uses the 8-lane AVX2 backend on\n"
                  "   each measured CPU group of pffft_x86_wide_class() (rule: 1.10x in\n"
                  "   each of the group's sweeps"
                  + (" or, for a size measured again, of those\n   sweeps alone" if again else "")
                  + "), and for real transforms on the inferred\n"
                  + ("   CPUs (1.25x in every sweep but those, within the L2 limit of\n" if again else
                     "   CPUs (1.25x in every sweep, within the L2 limit of\n") +
                  "   pffft_wide_select.h), in increasing order; the arrays hold one\n"
                  "   unused element when their count is 0. */\n\n"
                  "#ifndef PFFFT_WIDE_SIZES_H\n#define PFFFT_WIDE_SIZES_H\n")
        for table, prefix in [(enabled, f"{name}_") for name, _, enabled in groups] + [({"real": inferred}, "inferred_")]:
            for kind in sorted(table):
                values = table[kind]
                out.write(f"\n#define PFFFT_WIDE_{prefix.upper()}{kind.upper()}_COUNT {len(values)}\n")
                out.write(f"static const int pffft_wide_{prefix}{kind}_sizes[] = {{")
                for i, n in enumerate(values or [0]):
                    out.write(("\n  " if i % 10 == 0 else " ") + f"{n},")
                out.write("\n};\n")
        out.write("\n#endif /* PFFFT_WIDE_SIZES_H */\n")


def self_test():
    """negative controls for judge() and the empty-table output"""
    import os
    import tempfile

    def sweep(narrow, wide, narrow_lanes="SSE1-x4", wide_lanes=("SSE1-x8",) * 3):
        s = {}
        for op in GATED + AUXILIARY:
            s[("complex", 64, op, "native4")] = [(t, narrow_lanes) for t in narrow]
            s[("complex", 64, op, "wide")] = list(zip(wide, wide_lanes))
        return s

    good = sweep([200, 201, 202], [100, 101, 102])
    assert judge(good, "complex", 64)[0]
    assert judge(good, "complex", 64, MIN_SPEEDUP_INFERRED)[0]
    # 1.20x: enough for the measured table, not for the inferred one
    modest = sweep([120, 121, 122], [100, 100.5, 101])
    assert judge(modest, "complex", 64)[0]
    assert not judge(modest, "complex", 64, MIN_SPEEDUP_INFERRED)[0], "inferred margin"
    cases = {
        "NaN timing": sweep([200, 201, 202], [100, float("nan"), 102]),
        "infinite baseline": sweep([200, float("inf"), 202], [100, 101, 102]),
        "zero timing": sweep([200, 201, 202], [0, 101, 102]),
        "mixed backends": sweep([200, 201, 202], [100, 101, 102],
                                wide_lanes=("SSE1-x4", "SSE1-x4", "SSE1-x8")),
        "8-lane baseline": sweep([200, 201, 202], [100, 101, 102], narrow_lanes="SSE1-x8"),
        "unsupported size": sweep([200, 201, 202], [100, 101, 102], wide_lanes=("SSE1-x4",) * 3),
        "too slow": sweep([105, 106, 107], [100, 101, 102]),
        "overlap": sweep([150, 160, 170], [100, 140, 175]),   # medians 1.14x apart
        "too few samples": sweep([200, 201], [100, 101]),
        "missing": {},
    }
    for name, s in cases.items():
        assert not judge(s, "complex", 64)[0], name

    # zreorder and zconvolve slower with 8 lanes. The transforms take 200 and 100 here, or what 'times' says
    def slower(**times):
        s = {k: list(v) for k, v in good.items()}
        for op, pair in times.items():
            for build, t, lanes in zip(("native4", "wide"), pair, ("SSE1-x4", "SSE1-x8")):
                s[("complex", 64, op.replace("_", "-"), build)] = [(t * f, lanes) for f in (1.0, 1.001, 1.002)]
        return s
    rules = [
        (slower(reorder=(97, 100)), None),  # noise
        (slower(forward=(126, 100), reorder=(300, 300)), None),  # not slower: 1.07x with a transform does not matter
        (slower(forward=(126, 100), reorder=(288, 300)), "reorder 0.960x, with a transform 1.035x"),
        (slower(reorder=(10, 40)), None),  # 210 against 140 with a transform, 1.5x
        (slower(reorder=(50, 128)), "reorder 0.391x, with a transform 1.096x"),
        # one transform of the four that gains less than the others (130 against 110) decides
        *((slower(**{op: (130, 110), "reorder": (20, 28)}), "reorder 0.714x, with a transform 1.087x")
          for op in ("forward", "backward", "inplace_forward", "inplace_backward")),
        (slower(zconv=(97, 100)), None),
        (slower(zconv=(970, 1000)), "32 zconv with two transforms 0.976x"),  # longer than the transforms save
        (slower(zconv=(50, 56)), None),  # 400 + 32 * 50 = 2000 against 200 + 32 * 56 = 1992
        (slower(zconv=(50, 57)), "32 zconv with two transforms 0.988x"),
        *((slower(**{op: (130, 118), "zconv": (50, 54)}), "32 zconv with two transforms 0.992x")
          for op in ("forward", "backward", "inplace_forward", "inplace_backward")),
        # two transforms that gain little, each in place or not: 260 + 32 * 50 = 1860 against 236 + 32 * 51.5 = 1884
        *((slower(**{forward: (130, 118), backward: (130, 118), "zconv": (50, 51.5)}),
           "32 zconv with two transforms 0.987x")
          for forward in ("forward", "inplace_forward") for backward in ("backward", "inplace_backward")),
        # each by itself, also where the other passes only with its transforms
        (slower(reorder=(10, 40), zconv=(50, 56)), None),
        (slower(reorder=(10, 40), zconv=(50, 57)), "32 zconv with two transforms 0.988x"),
        (slower(reorder=(50, 128), zconv=(50, 56)), "reorder 0.391x, with a transform 1.096x"),
        # exactly at the limits, which the sums miss by their last bit: 110 against 100, and 2332.8 twice
        (slower(forward=(91, 70), reorder=(19, 30)), None),
        (slower(forward=(200, 100), backward=(200, 100), inplace_forward=(200, 100), inplace_backward=(200, 100),
                zconv=(60.4, 66.65)), None),
    ]
    for i, (s, loss) in enumerate(rules):
        for least in (MIN_SPEEDUP, 1.09 if loss else MIN_SPEEDUP_INFERRED):
            passed, reason = judge(s, "complex", 64, least)
            assert (passed, None if passed else reason) == (loss is None, loss), (i, reason)
    for op in ("forward", "backward", "inplace_forward", "inplace_backward"):
        # one of them with one that gains more is faster, 1931 against 1867
        assert judge(slower(**{op: (130, 118), "zconv": (50, 51.5)}), "complex", 64)[0], op
    # by the medians of the samples: one slow sample changes neither verdict, though it would change that of a mean
    for op in AUXILIARY:
        fails_by, passes_by = {"reorder": ((50, 128), (10, 40)), "zconv": ((50, 57), (50, 56))}[op]
        for pair, build, passes in ((fails_by, "native4", False), (passes_by, "wide", True)):
            s = slower(**{op: pair})
            s[("complex", 64, op, build)][2] = (5000.0, s[("complex", 64, op, build)][2][1])
            assert judge(s, "complex", 64)[0] == passes, (op, build)
    # ... in every sweep
    lost, kept = slower(zconv=(50, 57)), slower(zconv=(50, 56))
    assert tables([], [kept, kept])[0]["complex"] == [64] and tables([], [kept, lost, kept])[0]["complex"] == []
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "sizes.h")
        write_header(path, [("zen3", ["none.csv"], {"complex": [64, 128], "real": []}),
                            ("zen4", ["other.csv"], {"complex": [], "real": [128]})],
                     [])
        text = open(path).read()
        assert "#define PFFFT_WIDE_ZEN3_COMPLEX_COUNT 2" in text and "#define PFFFT_WIDE_ZEN3_REAL_COUNT 0" in text
        assert "#define PFFFT_WIDE_ZEN4_COMPLEX_COUNT 0" in text and "#define PFFFT_WIDE_ZEN4_REAL_COUNT 1" in text
        assert "#define PFFFT_WIDE_INFERRED_REAL_COUNT 0" in text and "INFERRED_COMPLEX" not in text
        padded = os.path.join(d, "pads.csv")
        with open(padded, "w") as out:
            out.write("build,pad,code_shift,precision,backend,kind,operation,n,repeat,"
                      "iterations,seconds,ns_per_call,checksum\n")
        try:
            read_sweep(padded)
        except SystemExit:
            pass
        else:
            raise AssertionError("a --pads CSV was accepted")
    veto_self_test()
    print("wide_size_table.py self-test passed")


def veto_self_test():
    """--veto and --keep-inferred on generated sweeps and pads runs"""
    import contextlib
    import io
    import os
    import sys
    import tempfile

    def write(path, header, rows):
        with open(path, "w", newline="") as out:
            out.write(",".join(header) + "\n")
            for row in rows:
                out.write(",".join(str(v) for v in row) + "\n")

    plain = ("build", "precision", "backend", "kind", "operation", "n", "repeat", "iterations", "seconds",
             "ns_per_call", "checksum")
    padded = plain[:1] + ("pad", "code_shift") + plain[1:]
    pads = [0, 480, 720, 816, 1136, 1424, 1696, 1856]

    def sweep(path, speed, kinds=("real",)):
        """speed(n, op) -> (native ns, wide ns); 3 samples each, 1% apart"""
        rows = []
        for kind in kinds:
            for n in (128, 256, 384):
                for op in GATED + AUXILIARY:
                    a, b = speed(n, op)
                    for r in range(3):
                        rows.append(("native4", "float", "SSE1-x4", kind, op, n, r, 10, 0.1, a * (1 + 0.01 * r), 0))
                        rows.append(("wide", "float", "SSE1-x8", kind, op, n, r, 10, 0.1, b * (1 + 0.01 * r), 0))
        write(path, plain, rows)

    def pads_run(path, sizes, timing, repeats=3, ops=GATED + AUXILIARY, pad_list=pads, wide_lanes="SSE1-x8",
                 shift=lambda build, pad: pad, reverse=False, repeat_id=lambda r: r, complex_timing=None):
        """timing(n, op, build, pad, repeat) -> ns; shift(build, pad) -> code shift; complex_timing: the same for
        complex sizes, if there are any"""
        rows = []
        for kind, time in (("real", timing),) + ((("complex", complex_timing),) if complex_timing else ()):
            for n in sizes:
                for op in ops:
                    for pad in pad_list:
                        for r in range(repeats):
                            for build, backend in (("native4", "SSE1+v3-x4"), ("wide", wide_lanes)):
                                rows.append((build, pad, shift(build, pad), "float", backend(pad) if callable(backend)
                                             else backend, kind, op, n, repeat_id(r), 10, 0.1,
                                             time(n, op, build, pad, r), 0))
        write(path, padded, rows[::-1] if reverse else rows)

    # 128: 2x everywhere (no confirmation); 256: forward 1.15x (needs confirmation);
    # 384: zconv 0.98x (needs confirmation, inferred-qualifying elsewhere 2x)
    def speed(n, op):
        if n == 256 and op == "forward":
            return 115.0, 100.0
        if n == 384 and op == "zconv":
            return 98.0, 100.0
        return 200.0, 100.0

    def good(n, op, build, pad, r):
        if build == "native4":
            return 99.5 + r if (n, op) == (384, "zconv") else 120.0 + r
        return 100.0 + r

    def run(*argv):
        saved = sys.argv
        sys.argv = ["wide_size_table.py"] + [str(a) for a in argv]
        try:
            text = io.StringIO()
            with contextlib.redirect_stdout(text):
                main()
            return text.getvalue()
        finally:
            sys.argv = saved

    def fails(message, *argv):
        try:
            run(*argv)
        except SystemExit as error:
            assert message in str(error), (message, str(error))
        else:
            raise AssertionError(f"accepted: {message}")

    def arrays(path, names=("hsw_real", "inferred_real")):
        text = open(path).read()
        result = {}
        for name in names:
            body = text.split(f"pffft_wide_{name}_sizes[] = {{")[1].split("}")[0]
            count = int(text.split(f"PFFFT_WIDE_{name.upper()}_COUNT ")[1].split()[0])
            result[name] = [int(v) for v in body.replace(",", " ").split()][:count]
        return result

    with tempfile.TemporaryDirectory() as d:
        a, b = os.path.join(d, "a.csv"), os.path.join(d, "b.csv")
        sweep(a, speed)
        sweep(b, speed)
        s = read_sweep(a)
        assert confirmation([s], "real", 128) is None
        assert confirmation([s], "real", 256) == "forward 1.150x"
        assert confirmation([s], "real", 384) == "zconv 0.980x"
        out = os.path.join(d, "sizes.h")
        run("--output", out, "--group", "hsw", a, b)
        base = arrays(out)
        assert base == {"hsw_real": [128, 256, 384], "inferred_real": [128, 384]}, base
        g, c = os.path.join(d, "gcc.csv"), os.path.join(d, "clang.csv")
        pads_run(g, [256, 384], good)
        pads_run(c, [256, 384], lambda *k: good(*k) + 0.001)
        run("--output", out, "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        assert arrays(out) == base, "confirmed sizes stay"
        assert "hsw pads: gcc: gcc.csv, clang: clang.csv (0 sizes vetoed)" in open(out).read()
        # sweeps of both kinds: a complex size enters the group's table alone, however fast, and its
        # veto does not take the real size of that length out of the inferred one
        m, k = os.path.join(d, "mixed1.csv"), os.path.join(d, "mixed2.csv")
        sweep(m, speed, ("complex", "real"))
        sweep(k, speed, ("complex", "real"))
        both = ("hsw_complex", "hsw_real", "inferred_real")
        run("--output", out, "--group", "hsw", m, k)
        assert arrays(out, both) == dict(base, hsw_complex=[128, 256, 384]), arrays(out, both)
        assert "INFERRED_COMPLEX" not in open(out).read()
        pads_run(g, [256, 384], good, complex_timing=lambda *v: good(*v) + 0.002)
        pads_run(c, [256, 384], lambda *v: good(*v) + 0.001, complex_timing=lambda n, op, build, pad, r: 130.0
                 if (n, op, build) == (384, "backward", "wide") else good(n, op, build, pad, r) + 0.003)
        run("--output", out, "--group", "hsw", m, k, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        assert arrays(out, both) == dict(base, hsw_complex=[128, 256]), arrays(out, both)
        pads_run(g, [256, 384], good)
        # zreorder exactly at 0.97 everywhere stays (with a transform it is at 1.085x, less than 1.10x)
        pads_run(c, [256, 384], lambda n, op, build, pad, r: (97.0 if build == "native4" else 100.0)
                 if (n, op) == (384, "reorder") else good(n, op, build, pad, r) + 0.001)
        run("--output", out, "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        assert arrays(out) == base, "0.97x is allowed"
        # one family slower in a gated mode: vetoed from both tables, even at 2x elsewhere
        pads_run(c, [256, 384], lambda n, op, build, pad, r: 130.0 if (n, op, build) == (384, "backward", "wide")
                 else good(n, op, build, pad, r) + 0.001)
        run("--output", out, "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        assert arrays(out) == {"hsw_real": [128, 256], "inferred_real": [128]}, arrays(out)
        # overlapping per-pad ranges in a gated mode
        pads_run(c, [256, 384], lambda n, op, build, pad, r: 115.0 + pad / 100 if (n, op, build) == (256, "forward",
                 "wide") else good(n, op, build, pad, r) + 0.001)
        run("--output", out, "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        assert arrays(out)["hsw_real"] == [128, 384], "overlap vetoes"
        # per-pad medians, not raw samples: one slow sample per pad does not overlap
        pads_run(c, [256, 384], lambda n, op, build, pad, r: 125.0 if (build, r) == ("wide", 2)
                 else good(n, op, build, pad, r) + 0.001)
        run("--output", out, "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        assert arrays(out) == base, "medians per pad"
        # an auxiliary below 0.97 at one pad (0.963x) while the medians of the per-pad medians give
        # 1.013x: the per-pad check alone vetoes it
        pads_run(c, [256, 384], lambda n, op, build, pad, r: ((96.3 if pad == 0 else 101.3) if build == "native4"
                 else 100.0) if (n, op) == (256, "zconv") else good(n, op, build, pad, r) + 0.001)
        rows = read_pads(c)
        assert statistics.median(statistics.median(s[1] for s in rows[("real", 256, "zconv", "native4", p)])
                                 for p in pads) > 101.0
        run("--output", out, "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        assert arrays(out)["hsw_real"] == [128, 384], "auxiliary per pad"
        # ... but not where the transforms make up for it at that pad: zreorder next to each of them, zconvolve 32 times
        # between two of them; what they take with 8 lanes there decides
        for op, native, taken, kept in (("reorder", 20.0, 100.0, [128, 384]), ("reorder", 95.0, 80.0, [128, 256, 384]),
                                        ("zconv", 96.3, 65.0, [128, 384]), ("zconv", 96.3, 55.0, [128, 256, 384])):
            def there(n, o, build, pad, r, op=op, native=native, taken=taken):
                if (n, pad) == (256, 480) and o == op:
                    return native if build == "native4" else 100.0
                if (n, pad) == (256, 480) and o in ("forward", "backward", "inplace-forward", "inplace-backward"):
                    return 120.0 if build == "native4" else taken
                return good(n, o, build, pad, r) + 0.001
            pads_run(c, [256, 384], there)
            run("--output", out, "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
            assert arrays(out)["hsw_real"] == kept, (op, native, taken, arrays(out))
        # ... at each of the pads, with either compiler
        pads_run(c, [256, 384], lambda *k: good(*k) + 0.001)
        lost = os.path.join(d, "lost.csv")
        for lose in ((op, family, pad) for op in AUXILIARY for family in ("gcc", "clang") for pad in pads):
            pads_run(lost, [256, 384], lambda n, op, build, pad, r, lose=lose: 70.0 if (n, build) == (256, "native4")
                     and (op, pad) == (lose[0], lose[2]) else good(n, op, build, pad, r) + 0.002)
            run("--output", out, "--group", "hsw", a, b, "--veto", "hsw",
                *(f"{name}={lost if name == lose[1] else path}" for name, path in (("gcc", g), ("clang", c))))
            assert arrays(out)["hsw_real"] == [128, 384], (lose, arrays(out))
        # coverage
        pads_run(c, [256, 384], lambda *k: good(*k) + 0.001)
        fails("same timings", "--output", out, "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={g}")
        fails("distinct names", "--output", out, "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"gcc={c}")
        # a family missing, or one the tool does not know
        fails("needs the families clang, gcc", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}")
        fails("needs the families clang, gcc", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"icc={c}")
        # the same timings with the rows in another order
        r2 = os.path.join(d, "reordered.csv")
        pads_run(g, [256, 384], good)
        pads_run(r2, [256, 384], good, reverse=True)
        fails("same timings", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={r2}")
        # code shifts: all the same, or different for the two labels at one pad
        pads_run(c, [256, 384], good, shift=lambda build, pad: 0)
        fails("one code shift each", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        pads_run(c, [256, 384], good, shift=lambda build, pad: pad + (64 if build == "wide" and pad == 480 else 0))
        fails("one code shift each", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        # one size duplicated between the families, the other measured apart
        pads_run(g, [256, 384], good)
        pads_run(c, [256, 384], lambda n, op, build, pad, r: good(n, op, build, pad, r) + (0.001 if n == 384 else 0))
        fails("same timings for real 256", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        # a size that only the second sweep sends to confirmation, vetoed by the first family only
        b2 = os.path.join(d, "b2.csv")
        sweep(b2, lambda n, op: (115.0, 100.0) if (n, op) == (128, "forward") else speed(n, op))
        assert confirmation([read_sweep(a)], "real", 128) is None
        pads_run(g, [128, 256, 384], lambda n, op, build, pad, r: 130.0 if (n, op, build) == (128, "backward", "wide")
                 else good(n, op, build, pad, r))
        pads_run(c, [128, 256, 384], lambda *k: good(*k) + 0.001)
        run("--output", out, "--group", "hsw", a, b2, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        assert arrays(out)["hsw_real"] == [256, 384], arrays(out)
        pads_run(g, [256, 384], good)
        # a path in the platform's own form names its file only
        assert os.path.basename(os.path.join("dir", "pads.csv")) == "pads.csv"
        pads_run(c, [256], good)
        fails("sizes missing [('real', 384)]", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        pads_run(c, [128, 256, 384], good)
        fails("not needed [('real', 128)]", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        pads_run(c, [256, 384], good, ops=GATED + ["reorder"])
        fails("zconv", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        pads_run(c, [256, 384], good, pad_list=pads[:7])
        fails("7 pads", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        pads_run(c, [256, 384], good, repeats=2)
        fails("2 samples", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        pads_run(c, [256, 384], good, wide_lanes="SSE1-x4")
        fails("not on x8 lanes", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        fails("not a --pads comparison", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={a}", f"clang={c}")
        fails("is not a group", "--group", "hsw", a, b, "--veto", "zen9", f"gcc={g}")
        # code shifts and repeats are integers: missing ones, and two spellings of one value
        pads_run(g, [256, 384], good)
        pads_run(c, [256, 384], good, shift=lambda build, pad: "" if pad == 480 else pad)
        fails("is not an integer", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        pads_run(c, [256, 384], good, shift=lambda build, pad: "00" if pad == 480 else pad)
        fails("one code shift each", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        pads_run(c, [256, 384], good, repeat_id=lambda r: ("0", "00", "1")[r])
        fails("distinct repeats", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        # one backend per case over the pads: a schedule change is no layout change
        pads_run(c, [256, 384], good, wide_lanes=lambda pad: "SSE1+df-x8" if pad == 480 else "SSE1-x8")
        fails("backends ['SSE1+df-x8', 'SSE1-x8']", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        # confirmation by an unsteady sample alone: separated interquartile ranges, every gated median
        # near 2x, one slow 8-lane sample of forward above the fastest 4-lane one
        unsteady = os.path.join(d, "unsteady.csv")
        rows = []
        for op in GATED + AUXILIARY:
            for r in range(3):
                rows.append(("native4", "float", "SSE1-x4", "real", op, 512, r, 10, 0.1, 200.0 + r, 0))
                rows.append(("wide", "float", "SSE1-x8", "real", op, 512, r, 10, 0.1,
                             250.0 if (op, r) == ("forward", 2) else 100.0 + r, 0))
        write(unsteady, plain, rows)
        s = read_sweep(unsteady)
        assert judge(s, "real", 512)[0] and confirmation([s], "real", 512) == "forward unsteady"
        pads_run(c, [256, 384], lambda *k: good(*k) + 0.001)
        fails("sizes missing [('real', 512)]", "--group", "hsw", unsteady, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        # --keep-inferred: real 384 fails in group "slow" only
        slow = os.path.join(d, "slow.csv")
        sweep(slow, lambda n, op: (110.0, 100.0) if n == 384 else (200.0, 100.0))
        run("--output", out, "--group", "hsw", a, b, "--group", "zen", slow)
        assert arrays(out)["inferred_real"] == [128]
        run("--output", out, "--group", "hsw", a, b, "--group", "zen", slow, "--keep-inferred", "zen", "real:384")
        assert arrays(out)["inferred_real"] == [128, 384]
        text = run("--report", "--group", "hsw", a, b, "--group", "zen", slow, "--keep-inferred", "zen", "real:384")
        assert "real         384 without zen: in the inferred table" in text, text
        assert "inferred: 2 real sizes (every sweep; 1 sizes judged without a group: zen)" in text, text
        # a size kept for a group stays in the inferred table though that group's pads veto it
        pads_run(c, [256, 384], lambda n, op, build, pad, r: 130.0 if (n, op, build) == (384, "backward", "wide")
                 else good(n, op, build, pad, r) + 0.001)
        out2 = os.path.join(d, "sizes2.h")
        run("--output", out2, "--group", "hsw", a, "--group", "zen", b, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        assert arrays(out2) == {"hsw_real": [128, 256], "inferred_real": [128]}, arrays(out2)
        run("--output", out2, "--group", "hsw", a, "--group", "zen", b, "--veto", "hsw", f"gcc={g}", f"clang={c}",
            "--keep-inferred", "hsw", "real:384")
        assert arrays(out2) == {"hsw_real": [128, 256], "inferred_real": [128, 384]}, arrays(out2)
        assert "inferred without zen: real 384" in open(out).read()
        fails("not real:N", "--group", "hsw", a, "--keep-inferred", "hsw", "real384")
        fails("not real:N", "--group", "hsw", a, "--keep-inferred", "hsw", "complex:384")
        # --again: 256 is slower now and leaves the group's table, 128 stays, and the inferred table with
        # them; a size that no older sweep had can enter
        new = os.path.join(d, "again.csv")
        sweep(new, lambda n, op: (105.0, 100.0) if n == 256 else (200.0, 100.0))
        rows = open(new).read().splitlines(True)
        with open(new, "w") as again_out:
            again_out.writelines(r.replace(",384,", ",512,") for r in rows)
        run("--output", out, "--group", "hsw", a, b, "--again", "hsw", new)
        assert arrays(out) == {"hsw_real": [128, 384, 512], "inferred_real": [128, 384]}, arrays(out)
        assert "hsw again: again.csv (3 sizes)\n" in open(out).read()
        assert "or, for a size measured again, of those\n   sweeps alone), and" in open(out).read()
        assert "every sweep but those, within" in open(out).read()
        run("--output", out2, "--group", "hsw", a, b)
        assert "measured again" not in open(out2).read() and "every sweep, within" in open(out2).read()
        text = run("--report", "--group", "hsw", a, b, "--again", "hsw", new)
        assert "hsw: sizes measured again" in text and "hsw: enabled 0 complex, 3 real sizes" in text, text
        assert "+inf" not in text[text.index("hsw: sizes measured again"):], text
        assert "real sizes (every sweep but those of --again)" in text, text
        # a real size measured again leaves the complex one of the same length alone
        run("--output", out, "--group", "hsw", m, k, "--again", "hsw", new)
        assert arrays(out, both)["hsw_complex"] == [128, 256, 384] and 256 not in arrays(out, both)["hsw_real"], out
        # every later sweep counts: 128 is slower in one of the two alone, whichever comes first; 384, too slow
        # in a sweep of the group's own, passes in both and enters the group's table, not the inferred one
        slow, new2 = os.path.join(d, "slow.csv"), os.path.join(d, "again2.csv")
        sweep(slow, lambda n, op: (105.0, 100.0) if n == 384 else (200.0, 100.0))
        sweep(new, lambda n, op: (200.0, 100.0))
        sweep(new2, lambda n, op: (105.0, 100.0) if n == 128 else (200.0, 100.0))
        run("--output", out2, "--group", "hsw", slow, a)
        before = arrays(out2)
        assert before["hsw_real"] == [128, 256] and 384 not in before["inferred_real"], before
        for order in ((new, new2), (new2, new)):
            run("--output", out, "--group", "hsw", slow, a, "--again", "hsw", *order)
            assert arrays(out) == {"hsw_real": [256, 384], "inferred_real": before["inferred_real"]}, arrays(out)
        fails("the same group", "--group", "hsw", a, "--again", "hsw", new, "--veto", "hsw", f"gcc={g}", f"clang={c}")
        fails("is not a group", "--group", "hsw", a, "--again", "zen", new)
        # --min-size: applied last to the group's table, after its veto, never to the inferred one
        run("--output", out2, "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}",
            "--min-size", "hsw", "real=256")
        assert arrays(out2) == {"hsw_real": [256], "inferred_real": [128]}, arrays(out2)
        assert "hsw only: real from 256 points" in open(out2).read()
        text = run("--report", "--group", "hsw", a, b, "--veto", "hsw", f"gcc={g}", f"clang={c}",
                   "--min-size", "hsw", "real=256")
        final = text.split("# hsw: final table, of the sizes that pass the rule\n")[1].splitlines()[:3]
        assert [line.split()[:3] for line in final] == [["real", "128", "off"], ["real", "256", "on"],
                                                        ["real", "384", "off"]], final
        assert "below --min-size" in final[0] and "vetoed: clang: backward slower" in final[2], final
        run("--output", out2, "--group", "hsw", a, b, "--min-size", "hsw", "real=none", "complex=64")
        assert arrays(out2) == {"hsw_real": [], "inferred_real": [128, 384]}, arrays(out2)
        run("--output", out2, "--group", "hsw", a, b, "--min-size", "hsw", "real=129")
        assert arrays(out2)["hsw_real"] == [256, 384], arrays(out2)
        for bad in ("real", "real=", "real=-1", "odd=64", "real=1e3"):
            fails("--min-size", "--group", "hsw", a, "--min-size", "hsw", bad)
        fails("a kind twice", "--group", "hsw", a, "--min-size", "hsw", "real=1", "real=2")
        # ... and to the pads: a size that it takes out needs none, but may have them, from both families; a real one
        # that passes for the inferred table (384; 256 is too slow for it) needs them for that, unless that table
        # judges it without this group
        ab = [os.path.join(d, name) for name in ("both-a.csv", "both-b.csv")]
        for path in ab:
            sweep(path, speed, ("real", "complex"))

        def two(path, real, cplx, extra=0.0):
            """pads runs of these real and complex sizes"""
            parts = []
            for sizes, kind in ((real, "real"), (cplx, "complex")):
                pads_run(path, sizes, lambda *k: good(*k) + extra)
                parts += [line.replace(",real,", f",{kind},") for line in open(path).read().splitlines()[1:]]
            write(path, padded, [line.split(",") for line in parts])

        cut = ("--output", out, "--group", "hsw", *ab, "--min-size", "hsw", "real=none", "complex=384")
        keep = ("--keep-inferred", "hsw", "real:384")
        veto = ("--veto", "hsw", f"gcc={g}", f"clang={c}")
        for real, cplx, more in (([384], [384], ()), ([256, 384], [256, 384], ()), ([384], [384], keep),
                                 ([], [384], keep), ([256], [384], keep)):
            two(g, real, cplx)
            two(c, real, cplx, 0.001)
            if more:  # the inferred table takes 384 by another group
                run(*cut, "--group", "zen", *ab, *more, *veto)
            else:
                run(*cut, *veto)
            assert arrays(out, ("hsw_complex", "hsw_real", "inferred_real")) == {
                "hsw_complex": [384], "hsw_real": [], "inferred_real": [128, 384]}, (real, cplx, more)
        # (complex 384 is not the real size of that length)
        two(g, [384], [])
        two(c, [384], [], 0.001)
        run(*cut[:-2], "real=none", "complex=none", *veto)
        assert arrays(out, ("hsw_complex", "hsw_real", "inferred_real")) == {
            "hsw_complex": [], "hsw_real": [], "inferred_real": [128, 384]}
        two(g, [], [384])
        two(c, [], [384], 0.001)
        fails("sizes missing [('real', 384)]", *cut, *veto)
        two(c, [384], [256, 384], 0.001)
        two(g, [384], [384])
        fails("sizes missing [('complex', 256)]", *cut, *veto)
        # real 384 passes for the inferred table here but not in another group's sweep, so it needs none
        third = os.path.join(d, "third.csv")
        sweep(third, lambda n, op: (115.0, 100.0) if n == 384 else (200.0, 100.0))
        other = ("--group", "zen", third)
        for more, needed in (((), "complex:384 real:384"), (("--group", "zen", *ab, *keep), "complex:384"),
                             (other, "complex:384")):
            for words in ((*cut[2:], *more), (*more, *cut[2:])):
                text = run("--report", *words)
                assert f"# hsw: sizes --veto needs pads runs of: {needed}\n" in text, text
        two(g, [], [384])
        two(c, [], [384], 0.001)
        for words in ((*cut, *other), (*cut[:2], *other, *cut[2:])):
            run(*words, *veto)
            assert arrays(out)["inferred_real"] == [128], arrays(out)
        # --leave-out: a size that passes, from the group's table alone
        text = run("--report", "--output", out, "--group", "hsw", *ab, "--leave-out", "hsw", "real:128", "complex:256")
        assert arrays(out, ("hsw_complex", "hsw_real", "inferred_real")) == {
            "hsw_complex": [128, 384], "hsw_real": [256, 384], "inferred_real": [128, 384]}, arrays(out)
        assert "hsw without real 128, complex 256: accuracy" in " ".join(open(out).read().split())
        assert "real         128 off  --leave-out\n" in text and "complex      128 on\n" in text, text
        # ... each group its own
        run("--output", out, "--group", "hsw", *ab, "--group", "zen", *ab, "--leave-out", "hsw", "real:128",
            "--leave-out", "zen", "complex:256")
        assert arrays(out, ("hsw_complex", "hsw_real", "zen_complex", "zen_real")) == {
            "hsw_complex": [128, 256, 384], "hsw_real": [256, 384], "zen_complex": [128, 384],
            "zen_real": [128, 256, 384]}
        text = " ".join(open(out).read().split())
        assert "hsw without real 128: accuracy" in text and "zen without complex 256: accuracy" in text, text
        fails("--leave-out hsw: real 384 is not in its table", "--group", "hsw", *ab, "--min-size", "hsw", "real=none",
              "--leave-out", "hsw", "real:384")
        fails("not complex:N or real:N: 128", "--group", "hsw", *ab, "--leave-out", "hsw", "128")
        fails("is not a group", "--group", "hsw", *ab, "--leave-out", "zen", "real:128")
        fails("is not a group", "--group", "hsw", a, "--min-size", "zen", "real=1")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output")
    parser.add_argument("--report", action="store_true")
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--group", action="append", nargs="+", metavar=("NAME", "SWEEP"),
                        help="a measured CPU group and its sweeps (repeatable)")
    parser.add_argument("--veto", action="append", nargs="+", metavar=("GROUP", "FAMILY=PADS"),
                        help="pads runs that confirm a group's narrow sizes (repeatable)")
    parser.add_argument("--again", action="append", nargs="+", metavar=("GROUP", "SWEEP"),
                        help="later sweeps that alone judge the sizes they have, for GROUP's table (repeatable)")
    parser.add_argument("--keep-inferred", action="append", nargs="+", metavar=("GROUP", "real:N"),
                        help="sizes the inferred table judges without GROUP's sweeps (repeatable)")
    parser.add_argument("--min-size", action="append", nargs="+", metavar=("GROUP", "KIND=N"),
                        help="the smallest size of each kind in GROUP's table, or none (repeatable)")
    parser.add_argument("--leave-out", action="append", nargs="+", metavar=("GROUP", "KIND:N"),
                        help="sizes that pass but stay out of GROUP's table for their accuracy (repeatable)")
    parser.add_argument("sweeps", nargs="*")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return
    groups = [(g[0], g[1:]) for g in (args.group or [])]
    if args.sweeps:
        groups.insert(0, ("zen3", args.sweeps))
    if not groups or any(not paths for _, paths in groups):
        parser.error("no sweep CSVs given")
    names = [name for name, _ in groups]
    veto_args, again_args, keep_args, cut_args, left_args = {}, {}, {}, {}, {}
    for option, store in ((args.veto, veto_args), (args.again, again_args), (args.keep_inferred, keep_args),
                          (args.min_size, cut_args), (args.leave_out, left_args)):
        for words in option or []:
            if words[0] not in names or words[0] in store or len(words) < 2:
                raise SystemExit(f"--veto / --again / --keep-inferred / --min-size / --leave-out: {words[0]} is not a "
                                 "group, is given twice, or has no values")
            store[words[0]] = words[1:]
    if set(veto_args) & set(again_args):
        raise SystemExit("--veto and --again for the same group")
    families = {}
    for name, words in veto_args.items():
        families[name] = []
        for word in words:
            family, sep, path = word.partition("=")
            if not sep or not family or not path:
                raise SystemExit(f"--veto {name}: not FAMILY=PADS: {word}")
            families[name].append((family, path))
    keep = {name: {n for _, n in parse_sizes(words, "real")} for name, words in keep_args.items()}
    left_out = {name: parse_sizes(words, "complex", "real") for name, words in left_args.items()}
    cuts = {name: parse_cut(words) for name, words in cut_args.items()}
    out, vetoed, notes = [], set(), []
    if args.report:
        print("# per group and size: 'on' passes the rule for the group (before --veto and\n"
              "# --min-size, whose final table follows the group's lines); '+inf' at least\n"
              "# 1.25x in the group's sweeps, provisional: the inferred table needs that in\n"
              "# every group's sweeps, except for the sizes --keep-inferred judges without a\n"
              "# group (listed with the final inferred table at the end); the verdict of each\n"
              "# sweep in order")
    every = [(name, [read_sweep(p) for p in paths]) for name, paths in groups]

    def inferred_sweeps(n):
        return [s for name, sweeps in every if n not in keep.get(name, ()) for s in sweeps]

    # before any veto
    _, inferred, _ = tables([], [s for _, sweeps in every for s in sweeps], inferred_sweeps)
    for (name, paths), (_, sweeps) in zip(groups, every):

        def counts(kind, n, cut=cuts.get(name, {}), kept=keep.get(name, ())):
            # (the inferred table judges the sizes in kept without this group's pads)
            return survives(cut, kind, n) or (kind == "real" and n in inferred and n not in kept)
        enabled, _, lines = tables(paths, sweeps)
        later_lines = []
        if name in again_args:
            later = [read_sweep(p) for p in again_args[name]]
            # (no sweep of these for the inferred table)
            later_enabled, _, later_lines = tables(again_args[name], later, lambda n: [])
            measured = sorted({(k[0], k[1]) for s in later for k in s})
            for kind in enabled:
                enabled[kind] = sorted([n for n in enabled[kind] if (kind, n) not in measured] + later_enabled[kind])
            notes.append(f"{name} again: " + ", ".join(os.path.basename(p) for p in again_args[name])
                         + f" ({len(measured)} sizes)")
        passed = {kind: list(sizes) for kind, sizes in enabled.items()}
        group_vetoes = {}
        if args.report:
            print(f"# {name}")
            print("\n".join(lines))
            if later_lines:
                print(f"# {name}: sizes measured again, which these lines judge (not for the inferred table)")
                print("\n".join(later_lines))
            if name not in again_args:
                needed = [f"{kind}:{n}" for kind in enabled for n in enabled[kind]
                          if counts(kind, n) and confirmation(sweeps, kind, n)]
                print(f"# {name}: sizes --veto needs pads runs of: {' '.join(needed) or 'none'}")
        if name in families:
            group_vetoes, veto_lines = vetoes(sweeps, enabled, families[name], counts)
            for kind, n in group_vetoes:
                enabled[kind].remove(n)
            vetoed |= {(name, kind, n) for kind, n in group_vetoes}
            if args.report:
                print(f"# {name}: pads confirmation")
                print("\n".join(veto_lines))
            notes.append(f"{name} pads: " + ", ".join(f"{f}: {os.path.basename(p)}" for f, p in families[name])
                         + f" ({len(group_vetoes)} sizes vetoed)")
        if name in cuts:
            for kind in cuts[name]:
                enabled[kind] = [n for n in enabled[kind] if survives(cuts[name], kind, n)]
            notes.append(f"{name} only: " + ", ".join(f"{kind} {'none' if v is None else f'from {v} points'}"
                                                       for kind, v in sorted(cuts[name].items())))
        if name in left_out:
            for kind, n in left_out[name]:
                if n not in enabled[kind]:
                    raise SystemExit(f"--leave-out {name}: {kind} {n} is not in its table")
                enabled[kind].remove(n)
            notes.append(f"{name} without " + ", ".join(f"{kind} {n}" for kind, n in left_out[name]) + ": accuracy")
        if args.report and (name in families or name in cuts or name in left_out):
            print(f"# {name}: final table, of the sizes that pass the rule")
            for kind in sorted(passed):
                for n in passed[kind]:
                    why = ("on" if n in enabled[kind] else f"off  vetoed: {group_vetoes[(kind, n)]}"
                           if (kind, n) in group_vetoes else "off  --leave-out"
                           if (kind, n) in left_out.get(name, ()) else "off  below --min-size")
                    print(f"{kind:7} {n:8} {why}")
        out.append((name, paths, enabled))
        print(f"{name}: enabled {len(enabled['complex'])} complex, {len(enabled['real'])} real sizes")
    for name, sizes in keep.items():
        notes.append(f"inferred without {name}: " + ", ".join(f"real {n}" for n in sorted(sizes)))

    for name, kind, n in vetoed:
        # a size judged without the group's sweeps is judged without its pads too
        if kind == "real" and n in inferred and n not in keep.get(name, ()):
            inferred.remove(n)
    kept = sorted((n, name) for name, sizes in keep.items() for n in sizes)
    if args.report and kept:
        print("# inferred: sizes judged without a group's sweeps and pads (--keep-inferred)")
        for n, name in kept:
            state = "in the inferred table" if n in inferred else "not in it (fails elsewhere)"
            print(f"real    {n:8} without {name}: {state}")
    print(f"inferred: {len(inferred)} real sizes (every sweep" + (" but those of --again" if again_args else "")
          + (f"; {len(kept)} sizes judged without a group: " + ", ".join(sorted(keep)) if kept else "") + ")")
    if args.output:
        write_header(args.output, out, inferred, notes, bool(again_args))


if __name__ == "__main__":
    main()
