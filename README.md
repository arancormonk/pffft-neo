<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com> -->
# pffft-neo

pffft-neo is a single-precision FFT library derived from
[PFFFT](https://github.com/marton78/pffft) by Julien Pommier, Hayati Ayguen,
Dario Mambro, Márton Danóczy and others. PFFFT is based on FFTPACK by
Dr Paul Swarztrauber of NCAR. See [License](#license).

## Quality checks

Run `tools/quality.sh` from a source checkout to run the same checks as the
Linux quality job. It checks SPDX headers and retained license texts, formatting,
shell scripts and workflows. It builds and tests the Clang Debug preset, builds
a separate CMake consumer that links `PFFFT::PFFFT` and checks an impulse
transform through the public header, and runs a benchmark smoke test.
It also runs clang-tidy and Cppcheck with the library's compilation database.
The quality job uses Bash 4+, CMake, Ninja, Python 3.8+, C and C++ compilers
(GCC among them on x86-64 Linux), Clang/LLVM (including clang-format and
run-clang-tidy), Cppcheck, gersemi, ShellCheck, shfmt and actionlint. Building
the library itself requires only C.

Run `tools/format.sh` to format C, C++, CMake and shell files. Use
`tools/format.sh --check` to check the same files. The generated AVX2 size
table follows its generator's layout. To enable the optional pre-commit hook
in a Git checkout, run `git config --local core.hooksPath .githooks`.
The hook checks staged content, including the staged formatting rules, and
leaves both the index and working files intact.

Run `python3 tools/check_licenses.py` for the SPDX and license-text check alone.
It also checks the copyright line of each file, and that files with upstream
code keep their upstream notice complete. It reads only the comment at the top
of a file: it does not find a notice further down, nor code copied without one.
When adding mixed-origin files, record their paths in the checker's `MIXED` table
with the hash of the upstream notice, which the checker prints.
Every clang-tidy warning fails the quality check, not only those that
`.clang-tidy` makes errors of. The FFT kernels compute their indices as `int`,
which holds them at every supported size (up to 2^26 points). Where a product
is a pointer offset they convert it explicitly, as in `in[(ptrdiff_t)(2 * k)]`:
a multiplication in the wider type, or the conversion of a sum such as `i + 1`,
compiles to other code.

`test_struct_buffers` compiles the library into the test, so that the
compiler sees the library together with callers whose buffers are members
of their structs. Its link-time-optimization variants (`_lto`) are built
only in a top-level GCC build with a single-configuration generator, a
build type, no CMake unity build, and a linker for GCC's LTO objects.

For the Linux ASan and UBSan checks, run the following with Clang and Ninja.
The ordinary build owns the instruction-set audit of the compiled library.
The sanitizer preset still runs the audit's assembly fixtures. The library
records whether its code outside the 8-lane backend was compiled for more
than baseline x86-64 (a marker in `src/pffft_common.c`); the audit skips
such a build, or fails it with `PFFFT_REQUIRE_ISA_AUDIT=1` in the
environment, as the CI jobs for baseline builds set. The marker also
records whether `PFFFT_DISABLE_FMA` was defined, however it was given; the
audit then rejects FMA instructions in the 8-lane code too. A MinGW (GNU
PE/COFF) link with `--gc-sections` drops the marker, and the audit then
fails with "no ISA marker". MSVC's 8-lane object of a build whose
definitions leave that backend out (`PFFFT_DISABLE_WIDE` defined outside
the CMake option, or a compiler older than the backend needs) holds a marker
that says so; the audit skips it and requires no 8-lane function. With
link-time optimization, however a project turns it on, the linker generates
the library's code: the audit sees it in the objects and covers the linked
`test_pffft_wide` too. GCC Release builds with `-finstrument-functions` pass;
Clang then emits the intrinsics of `<immintrin.h>` as functions of their own,
which fails the audit, so use `-finstrument-functions-after-inlining` with it.
On Linux the audit passes with the flags of each of CMake's build types. GCC
builds at `-O1` or `-Og`, which none of them uses, fail it: GCC adds no
`vzeroupper` there, and it reaches vectors on the stack through indexes that
the audit cannot prove aligned.

```sh
cmake --preset asan-ubsan-debug
cmake --build --preset asan-ubsan-debug --parallel
ctest --preset asan-ubsan-debug --parallel 4
```

Builds with assertions (Debug) check that every buffer handed to a public
function, the transforms' work buffer included, is aligned to 16 bytes, as
`pffft.h` asks, in every build: also where the backend itself would accept
less, as the one-lane scalar build does.

Use `tools/cleanup_local.sh --dry-run` to preview local build and analysis output,
then `tools/cleanup_local.sh` to remove it.

## Compare FFT performance

Build the same C++ driver against two library checkouts on the same machine.
Set `PFFFT_SOURCE_DIR` to the baseline source tree and use the current checkout
for the candidate. Use matching CMake options and compilers for both.

```sh
cmake -S benchmarks -B build/bench-base -G Ninja -DCMAKE_BUILD_TYPE=Release -DPFFFT_SOURCE_DIR=/path/to/baseline
cmake -S benchmarks -B build/bench-candidate -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/bench-base
cmake --build build/bench-candidate
python3 tools/bench_compare.py build/bench-base/bench_fft build/bench-candidate/bench_fft --output build/comparison.csv
```

The runner alternates build order, reports median nanoseconds per call and
writes the individual samples, backend and lane count to a new CSV. Positive
percentages mean the candidate took longer. The default covers real and
complex forward transforms and convolution pipelines at sizes 96, 320 and
1024. Use `--sizes`, `--operations all`, `--samples` and `--seconds` to
adjust the sweep. CI validates that the driver runs. Measure performance
on an idle machine.

The speed of a short transform also depends on where its code lies, and any
change to the library moves the code after it. On a Ryzen 9 5950X (Zen 3), the
same code at eight addresses ran real 96-point backward transforms in 42 to
58 ns (Clang, 4 lanes), and a GCC build with 8 lanes ran real 256-point forward
transforms 10% slower at its own address than at seven others. To tell such
effects from those of a change, configure both trees with
`-DPFFFT_BENCH_PADS=ON`, build them as above, and add `--pads`:

```sh
cmake -S benchmarks -B build/bench-base -G Ninja -DCMAKE_BUILD_TYPE=Release -DPFFFT_BENCH_PADS=ON -DPFFFT_SOURCE_DIR=/path/to/baseline
cmake -S benchmarks -B build/bench-candidate -G Ninja -DCMAKE_BUILD_TYPE=Release -DPFFFT_BENCH_PADS=ON
cmake --build build/bench-base
cmake --build build/bench-candidate
python3 tools/bench_compare.py build/bench-base/bench_fft build/bench-candidate/bench_fft --pads --output build/comparison.csv
```

The trees then also have `bench_fft-pad480` to `bench_fft-pad1856`, which link
that many bytes of code space between the driver (one compiled object for the
whole tree) and the library, and every executable writes a linker map. Before
timing, the run checks each tree's executables against their maps, objects and
library: all code of the driver before the pad, all code of the library after
it and moved by one amount, a different amount for each pad, the driver's code
not moved, and the same GNU property notes (such as those of
`-fcf-protection`) as `bench_fft`. Each configure also compiles a new stamp
into the driver, and every executable must carry the current one, so after a
reconfigure the whole tree must be rebuilt (building `bench_fft` builds the
whole family). The run stops with an error otherwise. The check trusts that the
executables and maps are the ones the build wrote; it does not detect files
copied or edited by hand. It prints each build's shifts (with GCC 16 on x86-64
they are multiples of 64 bytes, as GCC aligns small loops to 64 bytes) and the
static data sections that moved with them. It times every pad of both builds in a
shuffled order in which each build runs first equally often, and reports per
case the medians over the pads, each build's band (how far its speed moves
over its own pads) and a verdict: `slower` or `faster` when the candidate is
slower or faster at every pad than the baseline at any pad, otherwise
`overlap`, which does not mean equal. A run takes eight times as many
launches as a plain comparison, and its verdicts set no exit status. Load on
the machine widens the bands; drift or an effect of one executable file can
shift a whole range. The pads do not change the heap allocations, the
placement of the library's functions relative to each other, or where the
driver lies, which can differ between the two builds (the run says so), so a
difference beyond the bands can still come from those. The CSV gets each
sample's pad and the library's code shift; `wide_size_table.py` takes padded
runs only with `--veto`, to confirm the sizes of a table that pass narrowly
(see its description). The pads need Linux on x86 or AArch64 with GCC or Clang, Ninja or
Makefiles, and GNU ld, gold, lld or mold without link-time optimisation or
identical-code folding; configuring stops on other platforms and with any
`--icf` linker option in the CMake flag variables (options passed through
response files or other channels are not seen, as for the trust limit above),
and a link that drops part of a linked object fails the check. Custom linker scripts (for example with fill patterns) and
`-fno-unique-section-names` are not supported. Nor are links in which GNU ld
adds stubs of its own: on AArch64 its workaround for the Cortex-A53 erratum
843419, which GCC asks for by default on some distributions (the link
command that `gcc -###` prints then passes `--fix-cortex-a53-843419` to the
linker), adds veneers that depend on the page offset of
the code, so the pads change them and the check fails, naming the stubs. On
such a host compare `bench_fft` and each `bench_fft-padN` of the two trees
without `--pads`, pad by pad; the workaround is needed on the affected Cortex-A53
cores and should not be turned off there.

For dispatch-table research, compare the two backends within one default
build: `bench_fft` with the BACKEND `native` runs what `pffft_new_setup()`
runs where a table says 4 lanes (with the 4-lane FMA transforms, the
prefetching passes and the CPU vendor's depth-first and split thresholds),
and with `w8` the 8-lane backend with its own schedule:

```sh
python3 tools/bench_compare.py build/bench/bench_fft build/bench/bench_fft --backend native w8 \
    --labels native4 wide --operations all --samples 4 --kinds real --sizes 128 256 384 --output build/real.csv
```

Give only sizes the 8-lane backend supports (a forced `w8` setup of another
size ends the run), one kind per run, and join the CSVs of one sweep into one
file with one header: `wide_size_table.py` enables a size only if, in every
file of a group, every transform mode and the convolution pipeline are at least
1.10 times as fast with 8 lanes. `pffft_zreorder()` alone may take 3% longer,
or more where it is still 1.10 times as fast together with the transform next
to it, and a forward transform, 32 calls of `pffft_zconvolve()` and a backward
transform together may not take longer. Inspect it with
`python3 tools/wide_size_table.py --report build/sweep.csv`. With `--veto`, the
sizes of a group's table that pass narrowly or unsteadily must also hold at
every code layout: the tool names them, and takes a `--pads` run of each
compiler's build for exactly those sizes. With `--again`, sweeps of sizes that
were measured again, after a change of the code, alone judge those sizes. A
build with `-DPFFFT_ENABLE_WIDE_DISPATCH=OFF` is no baseline for this: it lacks
the 4-lane FMA transforms and the prefetching passes and uses the generic
thresholds, and on a Xeon E5-2697 v3 a comparison against it qualified real
transforms of 6144 to 20480 points (GCC 16) that took up to 27% longer with 8
lanes than with the default 4-lane code.

By default `pffft_new_setup()` runs the 8-lane backend on CPUs of a measured
class (`src/pffft_cpu_x86.h`), at the sizes of that class's table in
`src/pffft_wide_sizes.h`: Zen 3 (but its models 30h to 3Fh), Zen 4 (but the
MI300A), and Haswell-X (Intel family 6 model 3Fh: Xeon E5 and E7 v3, Core
i7-58xx and 59xx).

The sweeps of the server models, an EPYC 7763 (Zen 3) and an EPYC 9V74 (Zen 4)
on GitHub-hosted runners, are from October 2026; these CPUs were not measured
again. They compare builds of that time tuned for the CPU, whose 4-lane code
had fused multiply-adds; from 16 KiB per array on, a default build runs slower
4-lane code without them there. Adding up the times of the single operations, a
convolution with hundreds of products for each pair of transforms would take up
to 7% longer with 8 lanes at some of the sizes, in single sweeps; one with up
to 32 products at none.

On the other CPUs from Intel and AMD with AVX2 and FMA (a build with
`PFFFT_DISABLE_FMA` does not ask for FMA) it runs complex transforms with 8 lanes,
at every size the backend supports up to 1 MiB per array (131072 points; on AMD
8 MiB), and real ones with 4: Zen 2, those models of Zen 3 and Zen 4, Zen 5 and
later ones, Intel's client cores from Haswell on, hybrid CPUs included, and its
server cores from Ice Lake on. Without fused multiply-adds 384 points stay on 4
lanes there, for their accuracy.
These were not measured here. Upstream PFFFT takes 8
lanes for complex transforms on them too and measured them against 4: ordered
ones were 24 to 48% faster in the mean per CPU and compiler, unordered ones 20
to 53% (a Core i7-8700B, two Xeons and three EPYCs, from Coffee Lake and Zen 3
to Granite Rapids and Zen 5). What they take on the E-cores of a hybrid CPU is
not known. Everything runs with 4 lanes on CPUs that split a 256-bit operation
into two halves (Zen, Zen+, Intel's CPUs with E-cores alone), on Intel's server
cores between Haswell and Ice Lake (family 6 models 4Fh, 56h and 55h), whose
clock drops with 256-bit arithmetic as Haswell-X's does (below), and on CPUs of
other vendors.

On a Xeon E5-2697 v3 (Haswell-X), four
sweeps (GCC 16 and Clang 23, twice each) found 8 lanes faster back to back at
complex sizes from 128 points and real ones from 384 to 9600 points. A
transform run alone after other work, however, pays that CPU's AVX clock
transition. On the Xeon, one packed FMA (at 128 bits as well) or a run of
256-bit packed floating-point adds, subtracts or multiplies, after a stretch
without them, stalled the cores of the package for about 10 µs, ran them at 2.90
instead of 3.10 GHz (6.5% less work per unit of time) until 1.1 to 1.2 ms after
the last such instruction, and stalled them for about 10 µs again on the way
back. Packed 128-bit multiplies without FMA, scalar FMA, 256-bit integer, load
and store code and the 256-bit lane permute tried did not set it off. (That host
runs at its all-core turbo bins, with the deep idle states off; its one- and
two-core bins are 3.6 and 3.3 GHz.) Most of the cost falls on the work after the
transform, so how much of it a caller sees depends on how much work follows: one
transform followed by 11.6 ms of scalar work took about 100 µs longer in all,
transform and that work together, than with the 4-lane SSE code (8 lanes at
complex 256 and 1024 points; the 4-lane FMA transforms below at complex 80 to
2000). One complex transform of 2048 points
followed by 10 µs of other work took 35.8 µs with 8 lanes and 15.8 µs with 4;
from 16384 points 8 lanes won even so (72.2 against 80.7 µs). The Haswell-X
table therefore holds only complex sizes from 16384 points (`wide_size_table.py
--min-size`): 126 sizes from 17280 to 1920000 points. The other parts of that
model use it unmeasured.

Builds with the 8-lane backend (x86-64) also have transforms whose passes
prefetch the lines they write, compiled in a translation unit of their own
(`src/pffft_prefetch_tu.c`), so that the code of the other transforms stays
as it is. Where it takes 4 lanes, `pffft_new_setup()` uses them on Intel big
cores (family 6, not Atom, not hybrid parts) for arrays of at least half the
level-1 data cache, and for complex transforms on Ice Lake server cores from 1
MiB. On Haswell,
from 32 KiB per array on, they typically took 17 to 41% off backward and 8
to 33% off forward real transforms and 9 to 18% off complex ones (GCC), but
at lengths with factors 5 less: 20000 real points ran 8% faster backward and
2% faster forward. With Clang, forward real transforms below 128 KiB gained
less, and some lost time (8192 points 1%, 12000 points 2%, 20000 points 4%).
AMD CPUs, smaller transforms and the depth-first
schedule run the passes without prefetches, as do builds with
`-DPFFFT_ENABLE_WIDE_DISPATCH=OFF` and builds that compile `pffft.c` without
`src/pffft_prefetch_tu.c` and `PFFFT_PREFETCH_TU` (CMake defines it).
`-DPFFFT_DISABLE_PREFETCH=ON` leaves them out of the build. They give the
same bits for finite input (the payload of a NaN may differ, as between any
two compilations).

These builds also compile the 4-lane transforms a second time for AVX2 and
FMA (`src/pffft_v3_tu.c`): the same SSE code, VEX-encoded, with fused
multiply-adds, which runs only after the CPU check of the 8-lane backend.
`pffft_new_setup()` uses them for a 4-lane setup on a CPU with AVX2 and
FMA from 512 bytes per array on (real 128, complex 64 points): at every
larger size on Zen 3 desktop CPUs (Vermeer), and on other CPUs below 16
KiB per array, where the SSE code would not prefetch, except on Haswell-X.
Over the transform modes and the 4-lane sizes from 512 bytes per array on,
they took a median 15% (up to 28%) off the transforms on a Ryzen 9 5950X
and 9% (up to 19%) on a Xeon E5-2697 v3 (Haswell), back to back, with GCC
16 and Clang 23. On Haswell-X (Intel family 6 model 3Fh) `pffft_new_setup()`
does not use them by default: their fused multiply-adds set off the AVX clock
transition described above: on the Xeon one transform followed by 11.6 ms of
scalar work took about 100 µs longer in all than with the SSE code (complex 80
to 2000 points), while back to back they saved 1 to 12% of the time of unordered
forward transforms (GCC), so it took runs of about 300 (complex 2000 points) to
2700 (complex 256) transforms back to back to make up for it. Where other code on
the package keeps the AVX clock anyway, they saved 8.5 to 18% of that time. `target_compile_definitions(PFFFT PRIVATE
PFFFT_V3_HASWELL_EP=1)` keeps them on Haswell-X; its default setups otherwise
get the SSE code's accuracy. Broadwell and later Intel server parts use them as
other CPUs do, unmeasured. Below 512 bytes per array
the call into them cost about what they saved, and on the Xeon without
prefetching they were 3 to 5% slower than the SSE code out of the caches;
other CPUs were not measured. The choice is made per
setup before the schedule, so depth-first, split and prefetching requests
do not change it; such setups never prefetch. Their results differ from
those of the SSE code in the last bits, as those of the 8-lane backend do
(over the sizes and inputs of `fft_accuracy` up to 65536 points, the
pooled relative RMS error was lower in every case, by 5% in the geometric
mean), and within either code the schedules keep the guarantees above.
`-DPFFFT_DISABLE_V3=ON`, `-DPFFFT_DISABLE_FMA=ON` and
`-DPFFFT_ENABLE_WIDE_DISPATCH=OFF` leave them out; the first two keep the
8-lane backend, whose 256-bit floating-point arithmetic sets off Haswell-X's
transition too. A build whose own
flags for `src/pffft.c` enable FMA already (`-mfma` or an `-march` level
with it, MSVC's `/arch:AVX2` and later; `pffft.c` decides from its own
predefined macros) has the same arithmetic in its native code. There only
setups that run the 256-bit last pass described below use these transforms
by default: complex ones, by the same rule, on Haswell-X too, where the
native code has packed FMA in any case. As the plan and the schedule decide
about that pass, a schedule request can change that choice there, but not
the arithmetic. A project that compiles
`src/pffft.c` itself, without `src/pffft_v3_tu.c`, gets them too where
those flags have AVX2 and FMA: `pffft.c` then compiles them itself, which
adds 20 to 80 KB of code to its object. A parent
project sets options, definitions and include directories on the `PFFFT`
target, not on `src/pffft.c` itself (source-file properties): the library's
other units must compile as that file does and would not get them. With
CMake 3.19 or later such a configuration stops with an error; 3.18 builds
it, and its transforms can crash. The internal flags
`PFFFT_BACKEND_V3` and `PFFFT_BACKEND_NO_V3` (`src/pffft_internal.h`)
force either code, and `bench_fft` takes them as an optional sixth
argument (`native+v3`, `native+no-v3`; `bench_compare.py --backend BASE
CAND` passes one per build; `+split0` asks for the split limit 0), and
times setups with the operations `setup` and `setup-transform`;
`bench_compare.py` checks each build's reported backend against its request.

In these transforms the last pass of a complex transform (radix 4, 8 or 6,
one complex element per leg, no twiddles) runs with 256-bit kernels that
hold each element as `[re | im]` in one register: half the loads, stores
and arithmetic instructions of the SSE loop, plus a few lane-crossing
permutes. Each lane gets the operation of the SSE loop on the same operands
in the same order, so the stored results are the same bits, in every
rounding mode, except the sign and payload of a NaN (a NaN stays a NaN;
operations on the halves that are discarded can also raise floating-point
exception flags the SSE loop does not). A pass takes them where its array,
that of the whole transform or of a split block or depth-first leaf, has
more than 512 bytes (`PFFFT_V3_RI_MIN_BYTES` in `src/pffft_pass_config.h`;
below, their 32-byte loads of what the pass before stored in halves cannot
be forwarded). With the 4-lane FMA transforms forced, they took a median
3.3 to 4.0% off complex transforms of 640 bytes to 125 KiB per array on a
Ryzen 9 5950X (GCC 16 and Clang 23, against main and against the same
build without them, none slower over the code layouts), and an earlier
form of them 6.7 to 7.5% off those of 640 bytes to 16 KiB on a Xeon
E5-2697 v3. `pffft_new_setup()` gives them to the setups of these
transforms on CPUs whose cores execute 256-bit operations at full width:
AMD CPUs from Zen 2 on (every model that the 8-lane classes do not turn off,
later ones included) and a list of Intel
big cores with AVX2, client, server and hybrid parts (Haswell to Panther
and Wildcat Lake, Granite Rapids, Nova Lake, Diamond Rapids; `pffft_x86_ri_cpu()` in
`src/pffft_cpu_x86.h`). Only those two CPUs were measured: the other Intel
parts, the server and hybrid ones and Nova Lake and Diamond Rapids among
them, are enabled without a measurement. Cores that split 256-bit
operations in halves (Zen and Zen+, Hygon, Excavator, Intel's E-core-only
parts), unknown Intel models and other vendors' CPUs keep the SSE loop. The kernels run only in
setups that use the 4-lane FMA transforms, so on Haswell-X, which does not
use those by default, only in setups forced to them, in builds with
`PFFFT_V3_HASWELL_EP=1`, or where the library's own flags enable FMA.
`PFFFT_BACKEND_RI` and `PFFFT_BACKEND_NO_RI` force either: the same
results within the 4-lane FMA transforms and one schedule, but
`PFFFT_BACKEND_RI` also forces those transforms, whose last bits differ
from 8 lanes' or the native code's where `pffft_new_setup()` would pick
those. `pffft_internal_v3_ri_kernels()` tells how many kernel calls a
transform of a setup makes in either direction (none for a real
transform, a forward one of a single radix-4 pass, or where every last
pass is at or below the limit). `bench_fft` takes `+ri` and `+no-ri`, also
after `auto`; it refuses `+ri` where the transforms the operation times
run no kernel (`reorder`, `zconv` and `setup` time none) and reports `+ri`
only where they run one. With `PFFFT_BENCH_OFFSET=16` in its environment
it starts every buffer 16 bytes past a 64-byte line (also 32 or 48).

A library built for Haswell-X machines alone can have the 4-lane SSE code
VEX-encoded without FMA: `"-DCMAKE_C_FLAGS=-mavx -mno-fma"` with GCC or Clang,
or `target_compile_options(PFFFT PRIVATE -mavx -mno-fma)` in a parent project.
It then needs a CPU with AVX. On the Xeon its complex transforms of 512 bytes to
128 KiB per array and its real ones of 512 bytes to 256 KiB took 2.4 to 4.9%
less time than the default build's, back to back (geometric means of each kind,
with GCC 16 and Clang 23), with the same bits on every input tried. No clock
transition was detected in 1628 single transforms of up to 128 KiB per array;
the 8-lane transforms, complex ones from 17280 points, still set it off. A copy
of that code to choose at run time was measured and left out: from 512 bytes to
below 16 KiB per array it took 3.8 to 3.9% less time than the SSE code on the
Xeon, on a Ryzen 9 5950X it took 9 to 10% longer than the 4-lane FMA transforms,
and it would add at least 51 KB of code to x86-64 Release builds.

In builds with SSE or NEON the shortest 4-lane transforms, of 16, 32, 48 and 64
complex and of 32, 64, 96, 128 and 256 real points, have a function of their own
for each direction (`src/pffft_short_tu.c`). It takes the steps of the general
code, inlined and with the counts of their loops as constants, and gives the
same bits, but for the sign and payload of a NaN. Only a compiler that contracts
multiplications and additions across expressions (`-ffp-contract=fast`, and GCC
in its gnu dialects, on targets with fused ones), that reorders sums
(`-ffast-math`, `-fassociative-math`), or that evaluates scalars in excess
precision (x87), rounds inlined code otherwise than the general code, in the
last bits. A setup of such a length
runs its function if it is a native one (neither 8 lanes nor the 4-lane FMA
transforms, which most CPUs with AVX2 and FMA take from 512 bytes per array on:
complex 64, real 128), has the plan that the function follows, and runs breadth
first, without prefetching or line stores. With the default limits of
`src/pffft_pass_config.h` every native setup of these lengths does;
`PFFFT_TERMINAL_RADIX8=0`, for one, leaves the functions out, and
`PFFFT_REAL_RADIX6_MAX_BYTES` below 384 gives real 96 another plan. On a Ryzen
9 5950X they took 24 to 37% off the SSE code at complex 16 to 48 and 27 to 41%
at real 32 to 96, 16 to 32% at the longer ones (means over the eight modes; GCC
16, Clang 23), on the Cortex-A53 of a Raspberry Pi 3B 22 to 39% and 11 to 14%.
With four scalar lanes they took longer at some lengths, so such builds do not
have them. They are 37 to 63 KB of code at `-O3`;
`-DPFFFT_DISABLE_SHORT=ON` leaves them out. A project that compiles `pffft.c`
itself gets them with `src/pffft_short_tu.c`, compiled with the same flags, and
`PFFFT_SHORT_TU` defined for both.

Large real transforms, and with 4 lanes complex ones whose plan the
depth-first schedule does not take (lengths with a factor 5, or with 3s that
do not form the last radix-6 pass), are split (`PFFFT_SPLIT` in
`src/pffft_pass_config.h`):
the transform runs as a few transforms of contiguous blocks, each finished
while it is in the cache, plus one pass over the whole buffer, instead of
sweeping the whole buffer once per pass. `pffft_new_setup()` splits arrays
larger than `PFFFT_SPLIT_MAX_BYTES_REAL` or `..._COMPLEX` on Intel and AMD
CPUs (`_INTEL`, `_AMD`: real about 19.5 and 17.2 MiB, complex about 17.6
and 12.5 MiB, measured on Haswell and Zen 3), twice where a block is still
larger; other CPUs, Arm ones included (their classes, below, have no
limits), and builds without a CPU probe do not split unless the build
defines a limit. On Haswell, transforms of 32
MiB took 26% (real) and 23% (complex, 30 MiB) less time. The results are
those of the breadth-first schedule, bit for bit. Scalar builds (no SIMD
backend) on CPUs with FMA are the exception where the compiler contracts
multiply-adds across expressions: CMake compiles them with
`-ffp-contract=on` when the last `-ffp-contract=` in `CMAKE_C_FLAGS` and
`CMAKE_C_FLAGS_<CONFIG>` is `fast`, but fast contraction from other
channels (a parent project's `add_compile_options()`, a compiler default
such as GCC's for the `gnu` dialects, generator expressions) is not
inspected, and there split and depth-first results can differ from
breadth-first ones in the last bits, as any two compilations under fast
contraction can. The same holds for targets that evaluate floating point
in excess precision (x87, `FLT_EVAL_METHOD` not 0, as with
`-m32 -mno-sse`): they are outside the bit-for-bit guarantee between
schedules. So are builds with `-ffast-math` or `-fassociative-math`, which
let the compiler reorder sums, between the schedules and between the
line-store and plain passes of Arm CPUs (below). Such builds are also
outside the guarantee between the `[re | im]` kernels of the 4-lane FMA
transforms (above) and their SSE loop, which two schedules of one setup
can each run for the same transform: with `-ffp-contract=fast`, GCC 16 and
Clang 23 gave the same bits from both, but nothing promises it. To measure a
limit, `pffft_internal_new_setup_split()` (`src/pffft_internal.h`) takes it
as an argument, and the internal flags `PFFFT_BACKEND_SPLIT` and
`PFFFT_BACKEND_NO_SPLIT` force the schedule either way.

## Arm CPUs

On Linux and Android AArch64, builds with the NEON backend made by GCC or
Clang identify the CPUs at the first complex setup whose schedule depends on
them: a valid size from 512 KiB to below 8 MiB per buffer (8 N bytes) whose
plan can run depth first, or a setup that the whole-line stores (below) can
change. They read the MIDR of every CPU that
`/sys/devices/system/cpu/possible` lists
(`cpuN/regs/identification/midr_el1`) with `open` and `read`, allocating
nothing, and keep the result for the process; setups made at the same time
as that first one may read the files too, and all of them use the one result
that is kept. If every CPU is a Cortex-A53 or a Cortex-A55, complex
transforms from 512 KiB per buffer run the depth-first schedule
(`src/pffft_pass_config.h`), otherwise from 8 MiB, as on other CPUs. On the
Cortex-A53 of a Raspberry Pi 3B (512 KiB of L2 for the four cores) that took
28 to 40% off every complex transform mode from 512 KiB to 2 MiB per buffer.
The Cortex-A55 is not measured. It shares the setting because it is an
in-order core of the same family; its caches differ (a private L2 and a
shared L3), so the value is an extrapolation there. Systems that mix in
other core types (big.LITTLE), CPUs that are offline or whose files are
missing or unreadable (old kernels, containers, Android policies) keep the 8
MiB.

The class has no split limits: on the Cortex-A53 of the Raspberry Pi 3B the
split took 13 to 35% off real transforms of 320 KiB to 5.9 MiB per array and
2 to 32% off complex ones of 288 KiB to 5.9 MiB (two levels; the sizes with
complete results in every mode), but cost 4 to 13% from 8 MiB on, where the
second level's blocks come close to the size of the L2 or exceed it,
depending on the plan's factors, so no limit makes every larger size gain
(`src/pffft_pass_config.h`). A build that sets split limits for the class
(`-DCMAKE_C_FLAGS=-DPFFFT_SPLIT_MAX_BYTES_REAL_ARM_A53=...`,
`..._COMPLEX_ARM_A53`) also identifies the CPUs at the first setup whose
split depends on them: one with a plan the split takes for which the class's
limits and those of other CPUs give different split depths, as when the
array lies between the two limits, or only a first-level block does.

On systems whose CPUs are all Cortex-A53 (not A55), setups of real arrays
from 2 KiB and complex ones from 4 KiB also take transforms whose radix-4 passes store each output stream in
whole 64-byte lines, and whose ordered complex finalize does from 512 KiB,
compiled in a translation unit of their own (`src/pffft_lines_tu.c`), so that
the code of the other transforms stays as it is. FFTPACK's radix-4 passes
fill a line of each of their four output streams over two steps, between
stores to the other three; the A53 then reads every such line before it
writes it, and does not when a line is written whole by consecutive stores.
On a Raspberry Pi 3B that took 2 to 5% off real transforms from 2 to 24 KiB
per array, 9 to 30% from 32 to 320 KiB and 33 to 37% from 768 KiB to 16 MiB,
and off complex ones 3 to 31% from 4 to 256 KiB and 9 to 10.5% at the
depth-first sizes (geometric means over the eight modes). The results are
the same bits (not under `-ffast-math` or `-fassociative-math`, above). A
transform takes them only when its output and work buffers
start on a 64-byte line, as those of `pffft_aligned_malloc()` do (or work is
NULL): with buffers 16 to 48 bytes off the lines they gained nothing and
lost up to 8%. They lose on x86, and other Arm CPUs, the A55 included, are
not measured, so other systems keep the plain passes; Arm32, Apple and MSVC
builds do not have them. GCC and Clang builds with SIMD compile
`src/pffft_lines_tu.c` unless CMake knows the target is not Linux or Android
AArch64 (another `CMAKE_SYSTEM_NAME`, or an x86 `CMAKE_SYSTEM_PROCESSOR`; a
cross build whose toolchain file leaves the host's x86 processor name gets
no line stores), and the sources decide (`PFFFT_LINES_TARGET` in `src/pffft_pass_config.h`): where
they do not have them it compiles to no code.
`-DPFFFT_DISABLE_LINE_STORES=ON` leaves them out of the build;
`-DCMAKE_C_FLAGS=-DPFFFT_LINES_MIN_BYTES_REAL=...` and `..._COMPLEX` set the
threshold for other CPUs (`..._REAL_A53`, `..._COMPLEX_A53` for the A53;
`src/pffft_pass_config.h`).

`-DPFFFT_DISABLE_ARM_CPU_PROBE=ON` leaves the identification out. A build
for a known board can set the threshold itself:
`-DCMAKE_C_FLAGS=-DPFFFT_DEPTH_FIRST_MIN_BYTES=524288` for every CPU, or
`-DCMAKE_C_FLAGS=-DPFFFT_DEPTH_FIRST_MIN_BYTES_ARM_A53=...` for the A53 and
A55 alone.

### Measure on Arm runners

The `Arm benchmark` workflow (`.github/workflows/arm-bench.yml`) runs only
when started by hand (Actions, Arm benchmark, Run workflow, or `gh workflow
run arm-bench.yml -f runner=ubuntu-24.04-arm`). It runs `tools/arm_bench.sh`
on one of GitHub's Arm64 Linux runners and uploads its output as an
artifact. The script records the CPU (`lscpu`, selected fields of
`/proc/cpuinfo`, the MIDR of every CPU and the cache sizes), builds
`benchmarks/` with four lanes (`-DPFFFT_ENABLE_WIDE_DISPATCH=OFF`) once with
a depth-first threshold above every buffer (`bf`) and once per value of
`min_bytes` (`dfV`, by default 0, depth first wherever the plan allows), and
times each against `bf` with `tools/bench_compare.py`, one fresh process per
sample, on CPU 1. It also times `bf` against itself (the noise floor) and
against the default build, and checks with `fft_accuracy` that every build
ran the schedule it should, on four lanes (the default build by the
threshold of the Arm CPU class it found). `report.txt` has, per case, the
median of the paired ratios with a 90% interval, and per size whether every
mode was faster. The script runs on any Linux host the same way (`BENCH_*`
variables, listed in the script; `BENCH_JOBS=2` for a small board). The
runners are virtual machines on shared hosts, timed in nanoseconds without a
cycle counter, so a crossover found there needs confirming near the boundary
on other runs with the same MIDR before it becomes a threshold. The script
records the Arm CPU class the library finds and the CPUs of sysfs before and
after the timing and fails if they differ; a change in between that is
undone by the end is not seen, since the CPUs are not checked per sample.
With the defaults (complex, eight modes, 19 sizes up to 2^21 points, 5
samples) the script took 16 minutes on a Ryzen 9 5950X; expect 15 to 40
minutes on a runner (the sweep stops after 130, leaving time to upload what
it finished).

## Compare FFT accuracy

`benchmarks/` also builds `fft_accuracy`, which measures every transform
against a long-double reference DFT and hashes the results. Configure the two
build trees as for the timing comparison (or reuse them), then run

```sh
cmake --build build/bench-base --target fft_accuracy
cmake --build build/bench-candidate --target fft_accuracy
python3 tools/accuracy_compare.py build/bench-base/fft_accuracy build/bench-candidate/fft_accuracy
```

Both builds get the same inputs: for each real and complex size up to
`--max` (default 65536), 2 seeds (`--seeds`, `--seed-base`) of at least 8192
points each. Each size runs on the native lanes, on the 8-lane backend where
the build and CPU have it (forced, whatever the dispatch tables say), with
the forced depth-first, breadth-first and split schedules where they apply,
and as `pffft_new_setup()` picks (`--backends`); every row whose setup runs
split, at one level or two, must also give the bits of a breadth-first
setup, and the forward rows of a depth-first setup too. Builds with the
4-lane FMA transforms add rows for the native transforms and those forced
(`native-base`, `native-v3`, each also `-df`, `-bf` and `-split`), and a
column `v3`; those with the `[re | im]` kernels also `native-v3-ri` and
`native-v3-nori`, with the kernels forced or never taken (each also `-df`,
`-bf` and `-split`); `--map native-base=native` compares the native rows of such a
build with an older build's `native` rows, and fails unless both made the
same cases. A case is a backend, kind, size,
direction and ordering. The report lists which cases give the same bits (a
hash of inputs and outputs) and, for the others, the pass factors and the
pooled relative RMS errors of both builds.

The comparison fails on a check within a build (in place, `zreorder`, finite
output, the test suite's error limit, a split setup's bits), on cases the candidate lost (rows of
a forced schedule, which depend on the plan, only if `--backends` asks for
them), or if the candidate's error over the baseline's exceeds 1.05 at one
case (`--case-tol`) or 1.01 as the geometric mean over the sizes of a
backend, kind and direction, or over its powers of two or its sizes with a
factor 3, 5 or 15 (`--class-tol`). With other seeds a case's ratio moves by
0.4% in the median and at most 3%, a class mean by under 0.3%. `--bits`
requires every case to be bit-identical, for changes that should only move
data; `--hash-only` skips the reference. `--output` writes every case to a
CSV. The default run takes seconds; `--max 1048576`, which reaches the
native depth-first schedule, about 1.5 minutes on 32 threads (`--jobs`).

## License

Copyright (C) 2026 by arancormonk. Starting November 22, 2026, arancormonk's
original contributions to this distribution are licensed under the GNU General
Public License, version 2 or (at your option) any later version
(`GPL-2.0-or-later`). This includes arancormonk's work carried over from an
earlier fork of PFFFT, which is no longer online. The fork's last commit in
common with PFFFT is
[aa16fd3](https://github.com/marton78/pffft/tree/aa16fd3db58de4ba5dae8b0438440bb9da46b6fa);
some later changes of PFFFT were taken over by hand.
See [LICENSE](LICENSE) for the full GPLv2 text.

Inherited PFFFT and FFTPACK portions retain their original permissive terms.
Files with both project and upstream contributions carry the SPDX expression
`GPL-2.0-or-later AND LicenseRef-PFFFT` and keep the upstream
copyright notice at the top. See the
[upstream notices](third_party/pffft/LicenseRef-PFFFT.txt) for the copyright
notices, redistribution conditions, and disclaimers, including those specific
to the x86 FMA header. The [original PFFFT license](third_party/pffft/LICENSE.txt)
is also included.

When distributing a binary, include the license texts and notices. Standalone
CMake builds collect them in `pffft-neo-licenses/` in the build directory.
One way to meet GPLv2's source requirement is to distribute the complete
matching source tree, including the build scripts, alongside the binary.
