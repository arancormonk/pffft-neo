<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com> -->
# Development

How to check a change to the library. [Benchmarks and accuracy](benchmarking.md) is about measuring it,
[How the library picks its code](cpu-selection.md) about what runs where.

## Quality checks

Run `tools/quality.sh` from a source checkout to run the checks of the Linux quality job. The script

- checks SPDX headers and retained license texts, formatting, shell scripts and workflows,
- builds and tests the Clang Debug preset,
- builds a separate CMake consumer that links `PFFFT::PFFFT` and checks an impulse transform through the
  public header,
- builds and audits the library under the options of parent projects and other build types,
- runs a benchmark smoke test, and
- runs clang-tidy and Cppcheck with the library's compilation database.

CI also sets `PFFFT_REQUIRE_ISA_AUDIT=1` and `PFFFT_TEST_REQUIRE_V3=1`, so that checks which would be skipped
fail instead. Set both on an x86-64 machine with AVX2 and FMA to get the same result.

It needs Bash 4+, Git, CMake, Ninja, Python 3.8+ with PyYAML, C and C++ compilers (GCC among them on x86-64
Linux), GNU objdump (binutils), Clang/LLVM (including clang-format and run-clang-tidy), Cppcheck, gersemi,
ShellCheck, shfmt and actionlint. Building the library itself requires only C.

## Formatting

Run `tools/format.sh` to format C, C++, CMake and shell files. Use `tools/format.sh --check` to check the same
files. The generated AVX2 size table follows its generator's layout.

To enable the optional pre-commit hook in a Git checkout, run `git config --local core.hooksPath .githooks`.
The hook checks staged content, including the staged formatting rules, and leaves both the index and working
files intact.

## License headers

Run `python3 tools/check_licenses.py` for the SPDX and license-text check alone. It also checks the copyright
line of each file, and that files with upstream code keep their upstream notice complete. It reads only the
comment at the top of a file: it does not find a notice further down, nor code copied without one.

When adding mixed-origin files, record their paths in the checker's `MIXED` table with the hash of the
upstream notice, which the checker prints.

## Compiler and analyzer warnings

Every clang-tidy warning fails the quality check, not only those that `.clang-tidy` makes errors of.

The FFT kernels compute their indices as `int`, which holds them at every supported size (up to 2^26 points).
Where a product is a pointer offset they convert it explicitly, as in `in[(ptrdiff_t)(2 * k)]`. A
multiplication in the wider type, or the conversion of a sum such as `i + 1`, compiles to other code.

## Sanitizers

For the Linux ASan and UBSan checks, run the following with Clang and Ninja:

```sh
cmake --preset asan-ubsan-debug
cmake --build --preset asan-ubsan-debug --parallel
ctest --preset asan-ubsan-debug --parallel 4
```

The sanitizer preset leaves the instruction-set audit of the compiled library to the ordinary build. It still
runs the audit's assembly fixtures.

## Assertions

Builds with assertions (Debug) check that every buffer handed to a public function, the transforms' work
buffer included, is aligned to 16 bytes, as `pffft.h` asks. They do so in every build, also where the code
itself would accept less, as the one-lane scalar build does.

## Instruction-set audit

On x86-64, everything that runs before the CPU check must be baseline code (SSE2). The test
`check_isa_baseline` disassembles the compiled library and fails on anything else outside the AVX2 code. CMake
adds it on Linux and Windows, if it finds Python 3.8+ and GNU objdump.

**Builds for more than baseline x86-64.** The library records whether its baseline code was compiled for more
(a marker in `src/pffft_common.c`). The audit skips such a build, or fails it with `PFFFT_REQUIRE_ISA_AUDIT=1`
in the environment, as the CI jobs for baseline builds set. (That does not notice a build without the test.)
The marker also records whether
`PFFFT_DISABLE_FMA` was defined, however it was given. The audit then rejects FMA instructions in the 8-lane
code too.

**A missing marker.** A MinGW (GNU PE/COFF) link with `--gc-sections` drops the marker, and the audit then fails
with "no ISA marker".

**MSVC without the 8-lane code.** Where a build's definitions leave that code out (`PFFFT_DISABLE_WIDE` defined
outside the CMake option, or a compiler older than it needs), its object holds a marker that says so. The audit
skips the object and requires no 8-lane function.

**Link-time optimization.** However a project turns it on, the linker then generates the library's code. The
audit sees that in the objects and covers the linked `test_pffft_wide` too.

**Profiling hooks.** GCC Release builds with `-finstrument-functions` pass. Clang then emits the intrinsics of
`<immintrin.h>` as functions of their own, which fails the audit, so use
`-finstrument-functions-after-inlining` with it.

**Build types.** On Linux the audit passes with the flags of each of CMake's build types. GCC builds at `-O1` or
`-Og`, which none of them uses, fail it: GCC adds no `vzeroupper` there, and it reaches vectors on the stack
through indexes that the audit cannot prove aligned.

## Struct-buffer tests

`test_struct_buffers` compiles the library into the test, so that the compiler sees the library together with
callers whose buffers are members of their structs. Its link-time-optimization variants (`_lto`) are built only
in a top-level GCC build with a single-configuration generator, a build type, no CMake unity build, and a linker
for GCC's LTO objects.

## Cleaning up

Use `tools/cleanup_local.sh --dry-run` to preview local build and analysis output, then
`tools/cleanup_local.sh` to remove it.
