<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com> -->
# How the library picks its code

One build of the library holds several versions of its transforms. `pffft_new_setup()` picks one of
them from the CPU, the transform type and the length, and the setup keeps it. Nobody needs this page
to use the library. It is for those who want to know what runs on their CPU, change a choice, or work
on the code.

| Version | Source | Where it runs |
|---|---|---|
| 4 lanes with SSE, NEON or plain C, or one lane in plain C | `src/pffft.c` | Every build, wherever no other version is picked |
| 8 lanes with AVX2 | `src/pffft_wide_impl.h` | x86-64: [8 lanes](#8-lanes-on-x86-64) |
| 4 lanes with AVX2 and FMA | `src/pffft_v3_tu.c` | x86-64: [4 lanes with AVX2 and FMA](#4-lanes-with-avx2-and-fma) |
| 4 lanes with prefetching | `src/pffft_prefetch_tu.c` | Intel CPUs: [Prefetching passes](#prefetching-passes) |
| Functions of nine short lengths | `src/pffft_short_tu.c` | SSE and NEON: [Short lengths](#short-lengths) |
| 4 lanes with whole-line stores | `src/pffft_lines_tu.c` | Cortex-A53: [Whole-line stores](#whole-line-stores) |

`pffft_setup_simd_size()` returns the number of lanes that a setup uses. [Build options](building.md)
lists the options that leave a version out, and those that give one lane. With 4 or 8 lanes, large
transforms also run in another order: see [Large transforms](#large-transforms).

A size "per array" on this page is that of one buffer: 4 N bytes for N real points, 8 N bytes for N
complex points. Every measurement names its CPU. What was not measured is marked so.

## 8 lanes on x86-64

### Measured CPUs

By default the 8-lane version runs on CPUs of a measured class (`src/pffft_cpu_x86.h`), at the sizes
of that class's table in `src/pffft_wide_sizes.h`:

- Zen 3, but not its models 30h to 3Fh
- Zen 4, but not the MI300A
- Haswell-X (Intel family 6 model 3Fh: Xeon E5 and E7 v3, Core i7-58xx and 59xx), at large complex
  sizes only: see [Haswell-X](#haswell-x)

The sweeps of the server models, an EPYC 7763 (Zen 3) and an EPYC 9V74 (Zen 4) on GitHub-hosted
runners, are from October 2026. These CPUs were not measured again. The sweeps compare builds of that
time tuned for the CPU, whose 4-lane code had fused multiply-adds. From 16 KiB per array on, a default
build runs slower 4-lane code without them there. Adding up the times of the single operations, a
convolution with hundreds of products for each pair of transforms would take up to 7% longer with 8
lanes at some of the sizes, in single sweeps; one with up to 32 products at none.

### Other CPUs

These CPUs with AVX2 and FMA were not measured here (a build with `PFFFT_DISABLE_FMA` does not ask for
FMA):

- AMD: Zen 2, the models of Zen 3 and Zen 4 left out above, Zen 5 and later
- Intel: client cores from Haswell on, hybrid CPUs included, and server cores from Ice Lake on

They run complex transforms with 8 lanes, at every size that the 8-lane version supports up to 1 MiB
per array (131072 points; on AMD 8 MiB), and real ones with 4. Without fused multiply-adds, 384 points
stay on 4 lanes, for their accuracy.

Upstream PFFFT also takes 8 lanes for complex transforms on these CPUs and measured them against 4:
ordered ones were 24 to 48% faster in the mean per CPU and compiler, unordered ones 20 to 53% (a Core
i7-8700B, two Xeons and three EPYCs, from Coffee Lake and Zen 3 to Granite Rapids and Zen 5). What
they take on the E-cores of a hybrid CPU is not known.

Everything runs with 4 lanes on:

- CPUs that split a 256-bit operation into two halves (Zen, Zen+, Intel's CPUs with E-cores alone)
- Intel's server cores between Haswell and Ice Lake (family 6 models 4Fh, 56h and 55h), whose clock
  drops with 256-bit arithmetic as Haswell-X's does
- CPUs of other vendors

### Haswell-X

On a Xeon E5-2697 v3, four sweeps (GCC 16 and Clang 23, twice each) found 8 lanes faster back to back
at complex sizes from 128 points and real ones from 384 to 9600 points. A transform run alone after
other work, however, pays that CPU's AVX clock transition.

**What sets it off.** On the Xeon, one packed FMA (at 128 bits as well) or a run of 256-bit packed
floating-point adds, subtracts or multiplies, after a stretch without them:

1. stalled the cores of the package for about 10 µs,
2. ran them at 2.90 instead of 3.10 GHz (6.5% less work per unit of time) until 1.1 to 1.2 ms after
   the last such instruction,
3. stalled them for about 10 µs again on the way back.

Packed 128-bit multiplies without FMA, scalar FMA, 256-bit integer, load and store code and the
256-bit lane permute tried did not set it off. (That host runs at its all-core turbo bins, with the
deep idle states off; its one- and two-core bins are 3.6 and 3.3 GHz.)

**What it costs.** Most of the cost falls on the work after the transform, so how much of it a caller
sees depends on how much work follows. One transform followed by 11.6 ms of scalar work took about
100 µs longer in all, transform and that work together, than with the 4-lane SSE code (8 lanes at
complex 256 and 1024 points; the 4-lane FMA transforms at complex 80 to 2000). One complex transform
of 2048 points followed by 10 µs of other work took 35.8 µs with 8 lanes and 15.8 µs with 4. From
16384 points 8 lanes won even so (72.2 against 80.7 µs).

**What the library does.** The Haswell-X table holds only complex sizes from 16384 points
(`wide_size_table.py --min-size`): 126 sizes from 17280 to 1920000 points. The other parts of that
model use it unmeasured.

## 4 lanes with AVX2 and FMA

x86-64 builds compile the 4-lane transforms a second time for AVX2 and FMA (`src/pffft_v3_tu.c`): the
same SSE code, VEX-encoded, with fused multiply-adds. It runs only after the CPU check of the 8-lane
version.

`pffft_new_setup()` uses it for a 4-lane setup on a CPU with AVX2 and FMA from 512 bytes per array on
(real 128, complex 64 points):

- on Zen 3 desktop CPUs (Vermeer) at every larger size,
- on Haswell-X not at all by default,
- on other CPUs below 16 KiB per array, where the SSE code would not prefetch.

Broadwell and later Intel server parts use it as other CPUs do, unmeasured. The choice is made per
setup before the schedule, so requests for the depth-first or split schedule or for prefetching do not
change it. Such setups never prefetch.

**Measured.** Over the transform modes and the 4-lane sizes from 512 bytes per array on, it took a
median 15% (up to 28%) off the transforms on a Ryzen 9 5950X and 9% (up to 19%) on a Xeon E5-2697 v3
(Haswell), back to back, with GCC 16 and Clang 23. Below 512 bytes per array the call into it cost
about what it saved. On the Xeon without prefetching it was 3 to 5% slower than the SSE code out of
the caches; other CPUs were not measured.

**Accuracy.** Its results differ from those of the SSE code in the last bits. Over the sizes and
inputs of `fft_accuracy` up to 65536 points, the pooled relative RMS error was lower in every case, by
5% in the geometric mean.

**On Haswell-X** its fused multiply-adds set off the AVX clock transition described
[above](#haswell-x). On the Xeon one transform followed by 11.6 ms of scalar work took about 100 µs
longer in all than with the SSE code (complex 80 to 2000 points). Back to back it saved 1 to 12% of
the time of unordered forward transforms (GCC), so it took runs of about 300 (complex 2000 points) to
2700 (complex 256) transforms back to back to make up for it. Where other code on the package keeps
the AVX clock anyway, it saved 8.5 to 18% of that time. To use it on Haswell-X:

```cmake
target_compile_definitions(PFFFT PRIVATE PFFFT_V3_HASWELL_EP=1)
```

Default setups on Haswell-X otherwise get the accuracy of the SSE code.

**Leaving it out.** `-DPFFFT_DISABLE_V3=ON`, `-DPFFFT_DISABLE_FMA=ON` and
`-DPFFFT_ENABLE_WIDE_DISPATCH=OFF` do. The first two keep the 8-lane version, whose 256-bit
floating-point arithmetic sets off Haswell-X's transition too.

**Builds whose own flags have FMA.** A build whose flags for `src/pffft.c` enable FMA already (`-mfma`
or an `-march` level with it, MSVC's `/arch:AVX2` and later; `pffft.c` decides from its own predefined
macros) has the same arithmetic in its native code. There only setups that run the 256-bit last pass
use this version by default: complex ones, by the same rule, on Haswell-X too, where the native code
has packed FMA in any case. As the plan and the schedule decide about that pass, a schedule request
can change that choice there, but not the arithmetic.

### The 256-bit last pass

In these transforms the last pass of a complex transform (radix 4, 8 or 6, one complex element per
leg, no twiddles) runs with 256-bit kernels that hold each element as `[re | im]` in one register.
They need half the loads, stores and arithmetic instructions of the SSE loop, plus a few lane-crossing
permutes. Each lane gets the operation of the SSE loop on the same operands in the same order, so the
stored results are the same bits, in every rounding mode, except the sign and payload of a NaN. (A NaN
stays a NaN. Operations on the halves that are discarded can also raise floating-point exception flags
that the SSE loop does not.)

A pass takes them where its array, that of the whole transform or of a split block or depth-first
leaf, has more than 512 bytes (`PFFFT_V3_RI_MIN_BYTES` in `src/pffft_pass_config.h`). Below, their
32-byte loads of what the pass before stored in halves cannot be forwarded.

`pffft_new_setup()` gives them to the setups of these transforms on CPUs whose cores execute 256-bit
operations at full width (`pffft_x86_ri_cpu()` in `src/pffft_cpu_x86.h`):

- AMD CPUs from Zen 2 on: every model that the 8-lane classes do not turn off, later ones included
- a list of Intel big cores with AVX2, client, server and hybrid parts: Haswell to Panther and Wildcat
  Lake, Granite Rapids, Nova Lake, Diamond Rapids

Cores that split 256-bit operations in halves (Zen and Zen+, Hygon, Excavator, Intel's E-core-only
parts), unknown Intel models and other vendors' CPUs keep the SSE loop. The kernels run only in setups
that use the 4-lane FMA transforms. So on Haswell-X, which does not use those by default, they run only
in setups forced to them, in builds with `PFFFT_V3_HASWELL_EP=1`, or where the library's own flags
enable FMA.

**Measured.** Only two CPUs were; the other Intel parts, the server and hybrid ones and Nova Lake and
Diamond Rapids among them, are enabled without a measurement. With the 4-lane FMA transforms forced,
the kernels took a median 3.3 to 4.0% off complex transforms of 640 bytes to 125 KiB per array on a
Ryzen 9 5950X (GCC 16 and Clang 23, against main and against the same build without them, none slower
over the code layouts). An earlier form of them took 6.7 to 7.5% off those of 640 bytes to 16 KiB on a
Xeon E5-2697 v3.

**In tests.** `PFFFT_BACKEND_RI` and `PFFFT_BACKEND_NO_RI` (`src/pffft_internal.h`) force either loop.
Both give the same results within the 4-lane FMA transforms and one schedule. But `PFFFT_BACKEND_RI`
also forces those transforms, whose last bits differ from those of 8 lanes or the native code where
`pffft_new_setup()` would pick one of these. `pffft_internal_v3_ri_kernels()` tells how many kernel
calls a transform of a setup makes in either direction: none for a real transform, for a forward one
of a single radix-4 pass, or where every last pass is at or below the limit.

## Prefetching passes

x86-64 builds with the 8-lane version also have transforms whose passes prefetch the lines they write.
They are compiled in a file of their own (`src/pffft_prefetch_tu.c`), so that the code of the other
transforms stays as it is.

Where it takes 4 lanes, `pffft_new_setup()` uses them on Intel big cores (family 6, not Atom, not
hybrid parts) for arrays of at least half the level-1 data cache, and for complex transforms on Ice
Lake server cores from 1 MiB. The CPU must report a level-1 data cache of 16 KiB to 1 MiB, which a
virtual machine can hide. AMD CPUs, smaller transforms and the depth-first schedule run the passes
without prefetches.

**Measured.** On Haswell, from 32 KiB per array on, they typically took 17 to 41% off backward and 8 to
33% off forward real transforms and 9 to 18% off complex ones (GCC), but less at lengths with factors
5: 20000 real points ran 8% faster backward and 2% faster forward. With Clang, forward real transforms
below 128 KiB gained less, and some lost time (8192 points 1%, 12000 points 2%, 20000 points 4%).

**Leaving them out.** `-DPFFFT_DISABLE_PREFETCH=ON` and `-DPFFFT_ENABLE_WIDE_DISPATCH=OFF` do. So does a
build that compiles `pffft.c` without `src/pffft_prefetch_tu.c` and `PFFFT_PREFETCH_TU`.

## Short lengths

In builds with SSE or NEON, nine short 4-lane transforms have a function of their own for each
direction (`src/pffft_short_tu.c`): complex 16, 32, 48 and 64 points, and real 32, 64, 96, 128 and 256.
Such a function takes the steps of the general code, inlined and with the counts of their loops as
constants.

A setup of such a length runs its function if it

- is a native one: neither 8 lanes nor the 4-lane FMA transforms, which most CPUs with AVX2 and FMA
  take from 512 bytes per array on (complex 64, real 128),
- has the plan that the function follows, and
- runs breadth first, without prefetching or whole-line stores.

With the default limits of `src/pffft_pass_config.h` every native setup of these lengths does.
`PFFFT_TERMINAL_RADIX8=0`, for one, leaves the functions out, and `PFFFT_REAL_RADIX6_MAX_BYTES` below
384 gives real 96 another plan.

**Measured.** Time saved against the general code, means over the eight transform modes:

| CPU | Complex 16 to 48, real 32 to 96 | The longer ones |
|---|---|---|
| Ryzen 9 5950X, SSE code (GCC 16, Clang 23) | 24 to 37% (complex), 27 to 41% (real) | 16 to 32% |
| Cortex-A53 of a Raspberry Pi 3B | 22 to 39% | 11 to 14% |

With four scalar lanes they took longer at some lengths, so such builds do not have them.

**Leaving them out.** They are 37 to 63 KB of code at `-O3`. `-DPFFFT_DISABLE_SHORT=ON` leaves them out.

## Large transforms

A large transform does not fit the cache. Sweeping the whole buffer once per pass (breadth first) then
waits for memory. Two other schedules finish a part of the transform while it is in the cache:

**Depth first.** Complex transforms whose plan starts with radix-4 passes: powers of two, and lengths
whose 3 goes into a last radix-6 pass (with 8 lanes also some others with one 3). With 8 lanes the
schedule starts at 32 KiB per array. With 4 lanes it starts at 8 MiB, but in builds with the 8-lane
version, which check the CPU, at 512 KiB on Intel CPUs and 16 MiB on AMD CPUs (Arm CPUs:
[below](#depth-first)). Old CPUs whose CPUID has no leaf 7 count as others. The limits are `PFFFT_DEPTH_FIRST_MIN_BYTES` and its variants in
`src/pffft_pass_config.h`.

**Split.** Large real transforms, and with 4 lanes the complex ones whose plan the depth-first
schedule does not take: lengths with a factor 5, or with 3s that do not form the last radix-6 pass
(`PFFFT_SPLIT` in `src/pffft_pass_config.h`). The transform runs as a few transforms of contiguous
blocks, each finished while it is in the cache, plus one pass over the whole buffer.

`pffft_new_setup()` splits arrays larger than `PFFFT_SPLIT_MAX_BYTES_REAL` or `..._COMPLEX`, twice
where a block is still larger:

| CPU | Real | Complex | Measured on |
|---|---|---|---|
| Intel (`..._INTEL`) | about 19.5 MiB | about 17.6 MiB | Haswell |
| AMD (`..._AMD`) | about 17.2 MiB | about 12.5 MiB | Zen 3 |

Other CPUs, [Arm ones](#split-schedule) and those without CPUID leaf 7 included, and builds without a
CPU check do not split unless the build defines a limit. On Haswell, transforms of 32 MiB took 26% (real) and 23% (complex, 30 MiB)
less time.

**To measure a limit**, `pffft_internal_new_setup_split()` (`src/pffft_internal.h`) takes it as an
argument, and the internal flags `PFFFT_BACKEND_SPLIT` and `PFFFT_BACKEND_NO_SPLIT` force the schedule
either way.

## Rounding and reproducibility

Two CPUs can run different versions of a transform, so their results can differ in the last bits. So
can those of two builds. Within one version, most choices do not change a bit:

| Choice | Results |
|---|---|
| Split or breadth first | Same bits |
| Depth first or breadth first, same plan | Forward: same bits. Backward: the last bits differ |
| With or without prefetching | Same bits for finite input (the payload of a NaN may differ, as between any two compilations) |
| With or without whole-line stores | Same bits |
| Function of a short length or general code | Same bits, but for the sign and payload of a NaN |
| 256-bit last pass or SSE loop | Same bits, but for the sign and payload of a NaN |
| 4 lanes with AVX2 and FMA or the SSE code | The last bits differ |
| 8 lanes or 4 | The last bits differ |

Compiler flags can take the guarantee of the same bits away:

**Contraction across expressions** (`-ffp-contract=fast`, and GCC in its gnu dialects), on targets with
fused multiply-adds:

- The functions of the short lengths round otherwise than the general code, in the last bits.
- In scalar builds (no SIMD), split and depth-first results can differ from breadth-first ones, as any
  two compilations under fast contraction can. CMake therefore compiles scalar builds with
  `-ffp-contract=on` when the last `-ffp-contract=` in `CMAKE_C_FLAGS` and `CMAKE_C_FLAGS_<CONFIG>` is
  `fast`, unless options inherited from a parent project (`add_compile_options()`) name a mode, which
  then stays. Fast contraction that comes another way (a compiler default, such as GCC's for the gnu
  dialects, or generator expressions) is not inspected.
- The 256-bit last pass gave the same bits as the SSE loop with GCC 16 and Clang 23, but nothing
  promises it. Two schedules of one setup can each run one of the two for the same transform.

**Reordered sums** (`-ffast-math`, `-fassociative-math`): no guarantee between the schedules, between
the whole-line stores and the plain passes, for the short lengths, or for the 256-bit last pass.

**Excess precision** (x87: `FLT_EVAL_METHOD` not 0, as with `-m32 -mno-sse`): no guarantee between the
schedules or for the short lengths.

## A build for Haswell-X alone

A library built for Haswell-X machines alone can have the 4-lane SSE code VEX-encoded without FMA:
`"-DCMAKE_C_FLAGS=-mavx -mno-fma"` with GCC or Clang, or `target_compile_options(PFFFT PRIVATE -mavx
-mno-fma)` in a parent project. It then needs a CPU with AVX.

On the Xeon E5-2697 v3 its complex transforms of 512 bytes to 128 KiB per array and its real ones of
512 bytes to 256 KiB took 2.4 to 4.9% less time than the default build's, back to back (geometric means
of each kind, with GCC 16 and Clang 23), with the same bits on every input tried. No clock transition
was detected in 1628 single transforms of up to 128 KiB per array. The 8-lane transforms, complex ones
from 17280 points, still set it off.

A copy of that code to choose at run time was measured and left out. From 512 bytes to below 16 KiB per
array it took 3.8 to 3.9% less time than the SSE code on the Xeon. On a Ryzen 9 5950X it took 9 to 10%
longer than the 4-lane FMA transforms. And it would add at least 51 KB of code to x86-64 Release builds.

## Arm CPUs

### Identification

On Linux and Android AArch64, builds with the NEON version made by GCC or Clang identify the CPUs at
the first setup whose choice depends on them:

- a complex one from 512 KiB to below 8 MiB per array whose plan can run depth first, or
- a real or complex one that the whole-line stores can change.

They read the list of CPUs, `/sys/devices/system/cpu/possible`, and the MIDR of each
(`cpuN/regs/identification/midr_el1`), until one of them settles the class. That allocates nothing, and
the result is kept for the process. Setups made at the same time as that first one may read the files
too, and all of them use the one result that is kept.

Systems that mix in other core types (big.LITTLE), and CPUs that are offline or whose files are missing
or unreadable (old kernels, containers, Android policies) count as other CPUs.
`-DPFFFT_DISABLE_ARM_CPU_PROBE=ON` leaves the identification out.

### Depth first

If every CPU is a Cortex-A53 or a Cortex-A55, complex transforms from 512 KiB per array run the
depth-first schedule (`src/pffft_pass_config.h`), otherwise from 8 MiB, as on other CPUs. On the
Cortex-A53 of a Raspberry Pi 3B (512 KiB of L2 for the four cores) that took 28 to 40% off every
complex transform mode from 512 KiB to 2 MiB per array.

The Cortex-A55 is not measured. It shares the setting because it is an in-order core of the same
family. Its caches differ (a private L2 and a shared L3), so the value is an extrapolation there.

A build for a known board can set the threshold itself:
`-DCMAKE_C_FLAGS=-DPFFFT_DEPTH_FIRST_MIN_BYTES=524288` for every CPU, or
`-DCMAKE_C_FLAGS=-DPFFFT_DEPTH_FIRST_MIN_BYTES_ARM_A53=...` for the A53 and A55 alone.

### Split schedule

The A53 and A55 have no split limits by default. On the Cortex-A53 of the Raspberry Pi 3B the split
took 13 to 35% off real transforms of 320 KiB to 5.9 MiB per array and 2 to 32% off complex ones of
288 KiB to 5.9 MiB (two levels; the sizes with complete results in every mode). But it cost 4 to 13%
from 8 MiB on, where the second level's blocks come close to the size of the L2 or exceed it, depending
on the plan's factors. So no limit makes every larger size gain (`src/pffft_pass_config.h`).

A build that sets split limits for them (`-DCMAKE_C_FLAGS=-DPFFFT_SPLIT_MAX_BYTES_REAL_ARM_A53=...`,
`..._COMPLEX_ARM_A53`) also identifies the CPUs at the first setup whose split depends on them: one
with a plan the split takes for which these limits and those of other CPUs give different split depths,
as when the array lies between the two limits, or only a first-level block does.

### Whole-line stores

FFTPACK's radix-4 passes fill a line of each of their four output streams over two steps, between
stores to the other three. The Cortex-A53 then reads every such line before it writes it. It does not
when a line is written whole by consecutive stores.

On systems whose CPUs are all Cortex-A53 (not A55), setups of real arrays from 2 KiB and complex ones
from 4 KiB therefore take transforms whose radix-4 passes store each output stream in whole 64-byte
lines, if their plan has a step that can. The last step of an ordered complex forward transform
(`finalize`) stores whole lines from 512 KiB. These transforms are compiled in a file of their own
(`src/pffft_lines_tu.c`), so that the code of the others stays as it is.

A transform takes them only when its output buffer starts on a 64-byte line, as those of
`pffft_aligned_malloc()` do, and its work buffer does too or is `NULL`. With buffers 16 to 48 bytes off
the lines they gained nothing and lost up to 8%.

**Measured** on a Raspberry Pi 3B, geometric means over the eight modes:

- Real transforms took 2 to 5% less time from 2 to 24 KiB per array, 9 to 30% from 32 to 320 KiB and
  33 to 37% from 768 KiB to 16 MiB.
- Complex ones took 3 to 31% less from 4 to 256 KiB and 9 to 10.5% at the depth-first sizes.

They lose on x86. Other Arm CPUs, the A55 included, are not measured, so other systems keep the plain
passes. Arm32, Apple and MSVC builds do not have them.

**Building them.** GCC and Clang builds with SIMD compile `src/pffft_lines_tu.c` unless CMake knows that
the target is not Linux or Android AArch64 (another `CMAKE_SYSTEM_NAME`, or an x86
`CMAKE_SYSTEM_PROCESSOR`). The sources decide the rest (`PFFFT_LINES_TARGET` in
`src/pffft_pass_config.h`): where they do not have these transforms, the file compiles to no code. A
cross build whose toolchain file leaves the host's x86 processor name gets no whole-line stores.
`-DPFFFT_DISABLE_LINE_STORES=ON` leaves them out.

**Other thresholds.** `-DCMAKE_C_FLAGS=-DPFFFT_LINES_MIN_BYTES_REAL=...` and `..._COMPLEX` set them for
every CPU, `..._REAL_A53` and `..._COMPLEX_A53` for the A53 alone.
