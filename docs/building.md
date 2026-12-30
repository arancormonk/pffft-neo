<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com> -->
# Build options and embedding

The [README](../README.md) shows the usual CMake build. This page lists every option, the build
without CMake, and what a project has to know that sets compiler flags of its own.

## CMake options

| Option | Default | Effect |
|---|---|---|
| `PFFFT_BUILD_TESTS` | ON, but OFF inside another project | Build the tests. |
| `PFFFT_WARNINGS_AS_ERRORS` | ON, but OFF inside another project | A compiler warning stops the build. |
| `PFFFT_USE_SIMD` | ON | Use SSE or NEON where the compiler targets it. |
| `PFFFT_USE_SCALAR_VECT` | ON | Without SIMD, plain C code that works on four values at a time. With both options OFF it works on one at a time, and lengths start at 2 (real) and 1 (complex). |
| `PFFFT_ENABLE_WIDE_DISPATCH` | ON | On x86-64, include the code that is chosen at run time: 8 lanes with AVX2, 4 lanes with AVX2 and FMA, prefetching passes for Intel CPUs, and the limits for large transforms that suit Intel and AMD CPUs. |
| `PFFFT_DISABLE_FMA` | OFF | No fused multiply-adds, neither written out nor made by the compiler. |
| `PFFFT_DISABLE_V3` | OFF | Leave out the 4-lane transforms with AVX2 and FMA. |
| `PFFFT_DISABLE_PREFETCH` | OFF | Leave out the prefetching passes for Intel CPUs. |
| `PFFFT_DISABLE_SHORT` | OFF | Leave out the functions of nine short lengths. |
| `PFFFT_DISABLE_LINE_STORES` | OFF | Leave out the whole-line stores for Cortex-A53 systems. |
| `PFFFT_DISABLE_ARM_CPU_PROBE` | OFF | On AArch64 Linux and Android, never read the CPU identification from `/sys`. This leaves out the whole-line stores too. |

[How the library picks its code](cpu-selection.md) explains what these parts do. The sizes at which
they start are macros in `src/pffft_pass_config.h` and `src/pffft_cpu_x86.h`. A build sets one with,
for example, `-DCMAKE_C_FLAGS=-DPFFFT_DEPTH_FIRST_MIN_BYTES=524288`.

## Without CMake

Compile `src/pffft.c` and `src/pffft_common.c`. Put both `include/` and `include/pffft/` on the
include path, define `PFFFT_STATIC_DEFINE` for the library and for the code that calls it, and link
the math library where the system has one:

```sh
cc -O3 -DPFFFT_STATIC_DEFINE -Iinclude -Iinclude/pffft -c src/pffft.c src/pffft_common.c
```

These two files are a complete library with SSE or NEON code. With GCC or Clang on x86-64 they also
hold the 8-lane AVX2 code. That needs GCC 5 or Clang 10 or later, on Windows GCC 13 with optimization or
Clang 19, or MSVC 19.44 (Visual Studio 2022 17.14). Other compilers build the library without it.

The other `.c` files in `src/` add faster code for some CPUs and lengths. Each one is optional. To use
one, compile it with the flags and definitions of `pffft.c` and define its macro for every file of the
library:

| File | Macro | Adds |
|---|---|---|
| `src/pffft_wide_tu.c` | `PFFFT_WIDE_TU` | The 8-lane AVX2 code with MSVC. Compile this file with `/arch:AVX2`. |
| `src/pffft_v3_tu.c` | `PFFFT_V3_TU` | The 4-lane transforms with AVX2 and FMA, in builds with the 8-lane code. With MSVC, compile this file with `/arch:AVX2`. |
| `src/pffft_prefetch_tu.c` | `PFFFT_PREFETCH_TU` | The prefetching passes for Intel CPUs, in builds with the 8-lane code. |
| `src/pffft_short_tu.c` | `PFFFT_SHORT_TU` | The functions of nine short lengths, with SSE or NEON. |
| `src/pffft_lines_tu.c` | `PFFFT_LINES_TU` | The whole-line stores for Cortex-A53 systems, on AArch64 Linux and Android. |

With MSVC the second and third therefore need the first, unless `pffft.c` itself is compiled for AVX2.

Keep link-time optimization off for `pffft_wide_tu.c` and `pffft_v3_tu.c` (`/GL-` with MSVC,
`-fno-lto`). Otherwise AVX2 instructions can move into code that runs before the CPU check. The CMake
build also turns it off for `pffft_prefetch_tu.c` and `pffft_lines_tu.c`, so that they do not change the
code of the other transforms.

A project that compiles `src/pffft.c` with flags that include AVX2 and FMA (such as
`-march=x86-64-v3`, or `/arch:AVX2` with MSVC) has them in its ordinary 4-lane code. `pffft.c` then also
compiles the 4-lane transforms with the [256-bit last pass](cpu-selection.md#the-256-bit-last-pass)
itself, without `src/pffft_v3_tu.c`, which adds 20 to 80 KB of code to its object. With MSVC it also holds
the 8-lane code then, without `src/pffft_wide_tu.c`.

`tests/direct_source/CMakeLists.txt` is a working example, with MSVC too.

## Compiler flags of a parent project

Set options, definitions and include directories on the `PFFFT` target:

```cmake
target_compile_options(PFFFT PRIVATE -march=x86-64-v2)
```

Do not set them on `src/pffft.c` itself (source-file properties). The library's other files must be
compiled as that one is, and would not get them. With CMake 3.19 or later such a configuration stops
with an error. CMake 3.18 builds it, and its transforms can crash.

A flag that raises the instruction set, as in the example, raises what every CPU that runs the
program must have. The code that the library chooses at run time needs no such flag.

Flags that let the compiler change floating-point arithmetic (`-ffast-math`, `-ffp-contract=fast`)
weaken some guarantees: see [Rounding and reproducibility](cpu-selection.md#rounding-and-reproducibility).
