<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com> -->
# Benchmarks and accuracy

How to measure whether a change makes the library faster or slower, and whether it changes the results.
What was measured so far is in [How the library picks its code](cpu-selection.md).

## Compare two builds

Build the same C++ driver against two library checkouts on the same machine. Set `PFFFT_SOURCE_DIR` to
the baseline source tree and use the current checkout for the candidate. Use matching CMake options and
compilers for both.

```sh
cmake -S benchmarks -B build/bench-base -G Ninja -DCMAKE_BUILD_TYPE=Release -DPFFFT_SOURCE_DIR=/path/to/baseline
cmake -S benchmarks -B build/bench-candidate -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/bench-base
cmake --build build/bench-candidate
python3 tools/bench_compare.py build/bench-base/bench_fft build/bench-candidate/bench_fft --output build/comparison.csv
```

The runner alternates build order, reports median nanoseconds per call and writes the individual
samples, backend and lane count to a CSV, which must be a new file. Positive percentages mean the
candidate took longer. The default covers real and complex forward transforms and convolution pipelines
at sizes 96, 320 and 1024. Use `--sizes`, `--operations all`, `--samples` and `--seconds` to adjust the
sweep.

CI validates that the driver runs. Measure performance on an idle machine.

## Code layout

The speed of a short transform also depends on where its code lies, and any change to the library moves
the code after it. On a Ryzen 9 5950X (Zen 3), the same code at eight addresses ran real 96-point
backward transforms in 42 to 58 ns (Clang, 4 lanes), and a GCC build with 8 lanes ran real 256-point
forward transforms 10% slower at its own address than at seven others.

To tell such effects from those of a change, build both trees with `-DPFFFT_BENCH_PADS=ON` and add
`--pads`:

```sh
cmake -S benchmarks -B build/bench-base -G Ninja -DCMAKE_BUILD_TYPE=Release -DPFFFT_BENCH_PADS=ON -DPFFFT_SOURCE_DIR=/path/to/baseline
cmake -S benchmarks -B build/bench-candidate -G Ninja -DCMAKE_BUILD_TYPE=Release -DPFFFT_BENCH_PADS=ON
cmake --build build/bench-base
cmake --build build/bench-candidate
python3 tools/bench_compare.py build/bench-base/bench_fft build/bench-candidate/bench_fft --pads --output build/comparison-pads.csv
```

The trees then also have `bench_fft-pad480` to `bench_fft-pad1856`, which link that many bytes of code
space between the driver (one compiled object for the whole tree) and the library.

### What it reports

It times every pad of both builds in a shuffled order in which each build runs first equally often. A
run takes eight times as many launches as a plain comparison. For each case it reports the medians over
the pads, each build's band (how far its speed moves over its own pads) and a verdict:

- `slower` or `faster` when the candidate is slower or faster at every pad than the baseline at any pad
- otherwise `overlap`, which does not mean equal

The verdicts set no exit status. The CSV gets each sample's pad and the library's code shift.

Load on the machine widens the bands. Drift, or an effect of one executable file, can shift a whole
range. The pads do not change the heap allocations, the placement of the library's functions relative to
each other, or where the driver lies, which can differ between the two builds (the run says so). So a
difference beyond the bands can still come from those.

### What it checks first

Every executable writes a linker map. Before timing, the run checks each tree's executables against
their maps, objects and library, and stops with an error unless

- all code of the driver lies before the pad and has not moved,
- all code of the library lies after it and moved by one amount, a different one for each pad,
- the GNU property notes (such as those of `-fcf-protection`) are those of `bench_fft`, and
- every executable carries the stamp that the last configure compiled into the driver. After a
  reconfigure the whole tree must be rebuilt; building `bench_fft` builds the whole family.

It prints each build's shifts and the static data sections that moved with them. (With GCC 16 on x86-64
the shifts are multiples of 64 bytes, as GCC aligns small loops to 64 bytes.) The check trusts that the
executables and maps are the ones the build wrote. It does not detect files copied or edited by hand.

### What it needs

Linux on x86 or AArch64 with GCC or Clang, Ninja or Makefiles, and GNU ld, gold, lld or mold, without
link-time optimisation or identical-code folding. Configuring stops on other platforms and with any
`--icf` linker option in the CMake flag variables. Options passed through response files or other
channels are not seen. A link that drops part of a linked object fails the check.

Not supported are custom linker scripts (for example with fill patterns), `-fno-unique-section-names`,
and links in which GNU ld adds stubs of its own. On AArch64 its workaround for the Cortex-A53 erratum
843419 adds such stubs. They depend on the page offset of the code, so the pads change them, and the
check fails and names the stubs. GCC asks for the workaround by default on some distributions: the link
command that `gcc -###` prints then passes `--fix-cortex-a53-843419` to the linker. On such a host compare
`bench_fft` and each `bench_fft-padN` of the two trees without `--pads`, pad by pad. The workaround is
needed on the affected Cortex-A53 cores and should not be turned off there.

## Force a version

`bench_fft` takes the version to run as an optional sixth argument, and
`bench_compare.py --backend BASE CAND` passes one per build and checks what each build reports against
its request:

| Argument | Runs |
|---|---|
| `auto` | What `pffft_new_setup()` picks (the default) |
| `native` | 4 lanes (one in a one-lane build), as `pffft_new_setup()` runs them where a table says 4 lanes: with the 4-lane FMA transforms, the prefetching passes and the CPU vendor's depth-first and split thresholds |
| `w8` | 8 lanes with their own schedule. A size that the 8-lane version does not support ends the run |
| `native+v3`, `native+no-v3` | 4 lanes with or without the FMA transforms |
| `...+ri`, `...+no-ri` | The 256-bit last pass on any CPU with AVX2 and FMA, or never, also after `auto`. `+ri` forces the 4-lane FMA transforms too |
| `...+split0` | The split schedule with the limit 0 |

`bench_fft` refuses `+ri` where the transforms that the operation times run no such pass (`reorder`,
`zconv` and `setup` time none), and reports `+ri` only where they run one. In tests, the flags
`PFFFT_BACKEND_V3`, `PFFFT_BACKEND_NO_V3` and the others in `src/pffft_internal.h` make the same choices,
but `PFFFT_BACKEND_RI` succeeds where no such pass runs: `pffft_internal_v3_ri_kernels()` counts them.

The operations `setup` and `setup-transform` time setups. With `PFFFT_BENCH_OFFSET=16` in its environment
(also 32 or 48) `bench_fft` starts every buffer that many bytes past a 64-byte line.

## Dispatch tables

The sizes at which measured CPUs take 8 lanes are in `src/pffft_wide_sizes.h`, which
`tools/wide_size_table.py` generates from sweeps. To make a sweep, compare the two versions within one
default build:

```sh
cmake -S benchmarks -B build/bench -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/bench
python3 tools/bench_compare.py build/bench/bench_fft build/bench/bench_fft --backend native w8 \
    --labels native4 wide --operations all --samples 4 --kinds real --sizes 128 256 384 --output build/real.csv
```

Give only sizes the 8-lane version supports and one kind per run, and join the CSVs of one sweep into one
file with one header. Inspect it with `python3 tools/wide_size_table.py --report build/sweep.csv`.

A size gets 8 lanes only if all of this holds in every file of a group, with at least three samples per
case and build:

- Every transform mode and the convolution pipeline are at least 1.10 times as fast with 8 lanes, and the
  interquartile ranges of the two do not overlap.
- `pffft_zreorder()` alone takes at most about 3% longer (its speed is at least 0.97 times that of 4
  lanes), or more where it is still 1.10 times as fast together with the transform next to it.
- A forward transform, 32 calls of `pffft_zconvolve()` and a backward transform together do not take
  longer.

With `--veto`, the sizes of a group's table that pass narrowly or unsteadily must also hold at every code
layout: the tool names them, and takes a `--pads` run of each compiler's build for exactly those sizes. It
takes padded runs only this way (see its description). With `--again`, sweeps of sizes that were measured
again, after a change of the code, alone judge those sizes.

A build with `-DPFFFT_ENABLE_WIDE_DISPATCH=OFF` is no baseline for this. It lacks the 4-lane FMA transforms
and the prefetching passes and uses the generic thresholds. On a Xeon E5-2697 v3 a comparison against it
qualified real transforms of 6144 to 20480 points (GCC 16) that took up to 27% longer with 8 lanes than
with the default 4-lane code.

## Arm runners

The `Arm benchmark` workflow (`.github/workflows/arm-bench.yml`) measures from which size on the
depth-first schedule pays on an Arm CPU. It runs only when started by hand (Actions, Arm benchmark, Run
workflow, or `gh workflow run arm-bench.yml -f runner=ubuntu-24.04-arm`). It runs `tools/arm_bench.sh` on
one of GitHub's Arm64 Linux runners and uploads its output as an artifact. The script runs on any Linux
host the same way (`BENCH_*` variables, listed in the script; `BENCH_JOBS=2` for a small board).

The script

1. records the CPU: `lscpu`, selected fields of `/proc/cpuinfo`, the MIDR of every CPU and the cache sizes,
2. builds `benchmarks/` with four lanes (`-DPFFFT_ENABLE_WIDE_DISPATCH=OFF`), once with a depth-first
   threshold above every buffer (`bf`) and once per value of `min_bytes` (`dfV`, by default 0: depth first
   wherever the plan allows),
3. times each against `bf` with `tools/bench_compare.py`, one fresh process per sample, on the CPU that
   `BENCH_CPU` names (the workflow sets 1), and `bf` against itself (the noise floor) and against the default
   build,
4. checks with `fft_accuracy` that every build ran the schedule it should, on four lanes (the default build
   by the threshold of the Arm CPU class it found).

`report.txt` has, per case, the median change in time against `bf` in percent and, from three pairs on, its 90%
interval. A size counts as faster only if the whole interval of every mode is below zero.

The runners are virtual machines on shared hosts, timed in nanoseconds without a cycle counter. So a
crossover found there needs confirming near the boundary on other runs with the same MIDR before it becomes
a threshold. The script records the Arm CPU class the library finds and the CPUs of sysfs before and after
the timing and fails if they differ. A change in between that is undone by the end is not seen, since the
CPUs are not checked per sample.

With the defaults (complex, eight modes, 19 sizes up to 2^21 points, 5 samples) the script took 16 minutes on
a Ryzen 9 5950X. Expect 15 to 40 minutes on a runner. The sweep stops after 130, leaving time to upload what
it finished.

## Compare FFT accuracy

`benchmarks/` also builds `fft_accuracy`, which measures every transform against a long-double reference DFT
and hashes the results. Configure the two build trees as for the timing comparison (or reuse them), then run

```sh
cmake --build build/bench-base --target fft_accuracy
cmake --build build/bench-candidate --target fft_accuracy
python3 tools/accuracy_compare.py build/bench-base/fft_accuracy build/bench-candidate/fft_accuracy
```

The default run takes seconds, `--max 1048576` about 1.5 minutes on 32 threads (`--jobs`). In a default build
the 4-lane depth-first schedule starts at complex 65536 points on Intel CPUs and the Cortex-A53 and A55, at
2097152 on AMD CPUs and at 1048576 on others.

### What it covers

Both builds get the same inputs: for each real and complex size up to `--max` (default 65536), 2 seeds
(`--seeds`, `--seed-base`) of at least 8192 points each. Only the input of an unordered backward transform
comes from each build's own `pffft_zreorder()`, so its order may differ. A case is a backend, kind, size,
direction and ordering. Each size runs (`--backends`)

- on the native lanes,
- on the 8-lane version where the build and CPU have it (forced, whatever the dispatch tables say),
- with the forced depth-first, breadth-first and split schedules where they apply, and
- as `pffft_new_setup()` picks.

Every row whose setup runs split, at one level or two, must also give the bits of a breadth-first setup,
and the forward rows of a depth-first setup too.

`native-base` rows never use the 4-lane FMA transforms. Where the build and CPU have those, `native-v3` rows
force them, and `native-v3-ri` and `native-v3-nori` rows also allow their 256-bit last pass on any CPU or never
take it.
Each of these also comes with `-df`, `-bf` and `-split`. The column `v3` tells which rows used the FMA
transforms. `--map native-base=native` compares the native rows of a build with the `native` rows of an older
one that did not have them, and fails unless both made the same cases.

### What it reports

The report counts the cases that give the same bits (a hash of inputs and outputs). It lists those that
differ, one line for each backend, kind, size and direction, with the pass factors and the pooled relative RMS
errors of both builds: at most 40 lines, or all with `-v`. `--output` writes every case to a new CSV.

The comparison fails on

- a check within a build: in place, `zreorder`, finite output, the test suite's error limit, the number of
  lanes, the bits of a split setup and of a depth-first one (forward),
- cases the candidate lost (rows of a forced schedule, which depend on the plan, only if `--backends` asks
  for them), and a backend that `--backends` asks for without a case in both builds,
- the 8-lane version in one build only,
- an error of the candidate over the baseline's of more than 1.05 at one case (`--case-tol`), or more than
  1.01 as the geometric mean over the sizes of a backend, kind and direction, or over its powers of two or its
  sizes with a factor 3, 5 or 15 (`--class-tol`).

With other seeds a case's ratio moves by 0.4% in the median and at most 3%, a class mean by under 0.3%.

`--bits` requires every case that both builds have to be bit-identical, for changes that should only move
data. Cases that only the candidate has are counted, with up to five named, and fail only with `--map`.
`--hash-only` skips the reference.
