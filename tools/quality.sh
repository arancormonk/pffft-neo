#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
set -euo pipefail
cd "$(dirname "$0")/.."
shopt -s globstar nullglob

python3 tools/check_licenses.py
python3 tools/test_check_licenses.py
tools/format.sh --check
shellcheck tools/*.sh tests/*.sh .githooks/pre-commit
actionlint .github/workflows/*.yml

cmake --preset quality
cmake --build build/quality --parallel 4
# (an SSE or NEON build has the functions of the shortest transforms)
PFFFT_TEST_REQUIRE_SHORT=1 ctest --parallel 4 --test-dir build/quality --output-on-failure --no-tests=error
cmake -S tests/consumer -B build/consumer -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build/consumer --parallel 4
ctest --test-dir build/consumer --output-on-failure --no-tests=error
# The tests that check the library's choices against its tuning, with
# definitions that a parent project gives the library alone
cmake -S tests/private_definitions -B build/private-definitions -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/private-definitions --parallel 4 --target test_pffft_accuracy_float test_pffft_wide \
  test_pffft_accuracy_lines test_pffft_accuracy_v3ri
ctest --test-dir build/private-definitions \
  -R '^(test_pffft_accuracy_float|test_pffft_wide|test_pffft_accuracy_lines|test_pffft_accuracy_v3ri)$' \
  --output-on-failure --no-tests=error
# The library's options in its order in every target that compiles its
# code or code linked with it, under a parent's directory option and an
# earlier option of PFFFT's own (x86-64 -march options)
if [[ $(uname -m) == x86_64 ]]; then
  rm -rf build/option-order
  cmake -S tests/option_order -B build/option-order -G Ninja -DCMAKE_BUILD_TYPE=Release > /dev/null
  python3 tests/option_order/check_options.py build/option-order
  cmake --build build/option-order --parallel 4 > /dev/null
fi
# pffft_v3_tu.c with other instruction set options than pffft.c
# (tests/option_order): the unit compiles the 4-lane FMA copy whatever its
# flags, and pffft.c uses it
if [[ $(uname -m) == x86_64 ]]; then
  rm -rf build/option-order-unit
  cmake -S tests/option_order -B build/option-order-unit -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS=-march=x86-64 -DT_UNIT_FLAGS=ON > /dev/null
  cmake --build build/option-order-unit --parallel 4 > /dev/null
  ctest --test-dir build/option-order-unit/pffft -R '^(test_pffft_float|test_pffft_accuracy_v3ri)$' \
    --output-on-failure --no-tests=error
  if [[ $(uname -s) == Linux ]]; then
    PFFFT_REQUIRE_ISA_AUDIT=1 ctest --test-dir build/option-order-unit/pffft -R '^check_(isa_baseline|v3_names)$' \
      --output-on-failure --no-tests=error
  fi
fi
# A parent project that sets compile properties on pffft.c's source itself,
# which the library's other units would not get: the configuration stops and
# names the property
for property in COMPILE_FLAGS COMPILE_OPTIONS COMPILE_DEFINITIONS COMPILE_DEFINITIONS_RELEASE COMPILE_DEFINITIONS_ \
  INCLUDE_DIRECTORIES; do
  rm -rf build/source-property
  status=0
  output=$(cmake -S tests/option_order -B build/source-property -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DT_SOURCE_PROPERTY=$property 2>&1) || status=$?
  output=$(tr -s ' \n' ' ' <<< "$output") # (CMake wraps its messages)
  if [[ $status == 0 || $output != *"src/pffft.c has compile properties of its own ($property)"* ]]; then
    echo "$property on src/pffft.c: not rejected"
    exit 1
  fi
done
# The instruction audit of builds with profiling hooks in every function.
# The hooks take the address of each function they are in, so that of an
# inlined helper would keep a copy of it that nothing calls, which the audit
# cannot prove: ALWAYS_INLINE leaves the helpers without hooks. Clang also
# puts them in the functions of <immintrin.h>, unless it adds them after
# inlining (docs/development.md). Without a build type nothing is optimized,
# and the helpers of the 8-lane steps are functions (W8_INLINE): no hooks
# there either.
if [[ $(uname -s) == Linux && $(uname -m) == x86_64 ]]; then
  for build in gcc:Release:-finstrument-functions clang:Release:-finstrument-functions-after-inlining \
    clang::-finstrument-functions-after-inlining; do
    IFS=: read -r compiler type option <<< "$build"
    rm -rf build/instrumented
    cmake -S . -B build/instrumented -G Ninja -DCMAKE_BUILD_TYPE="$type" -DCMAKE_C_COMPILER="$compiler" \
      "-DCMAKE_C_FLAGS=-march=x86-64 $option" > /dev/null
    cmake --build build/instrumented --parallel 4 --target PFFFT > /dev/null
    PFFFT_REQUIRE_ISA_AUDIT=1 ctest --test-dir build/instrumented -R '^check_(isa_baseline|v3_names)$' \
      --output-on-failure --no-tests=error
  done
fi
# The instruction audit under a parent project that turns on link-time
# optimization through its compile options, which no CMake property shows:
# the linker writes the library's code, so the linked program is audited,
# whether the objects hold machine code too (fat) or not
if [[ $(uname -s) == Linux && $(uname -m) == x86_64 ]]; then
  for options in -flto "-flto;-ffat-lto-objects"; do
    rm -rf build/parent-lto
    cmake -S tests/parent_lto -B build/parent-lto -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=gcc \
      -DCMAKE_C_FLAGS=-march=x86-64 "-DT_LTO_OPTIONS=$options" > /dev/null
    cmake --build build/parent-lto --parallel 4 --target test_pffft_wide > /dev/null
    PFFFT_REQUIRE_ISA_AUDIT=1 ctest --test-dir build/parent-lto/pffft -R '^check_isa_baseline$' \
      --verbose --no-tests=error | tee build/parent-lto/audit.log
    grep -q 'test_pffft_wide: OK' build/parent-lto/audit.log
  done
fi
# The instruction audit of CMake's other optimized build types (-O2, -Os).
# With -fno-builtin-memcpy every memcpy() of the 8-lane code is a call of
# other code, where GCC adds no vzeroupper at -Os.
if [[ $(uname -s) == Linux && $(uname -m) == x86_64 ]]; then
  for build in "gcc RelWithDebInfo" "gcc MinSizeRel" "gcc MinSizeRel -fno-builtin-memcpy" "clang RelWithDebInfo" \
    "clang MinSizeRel"; do
    read -r compiler type option <<< "$build"
    rm -rf build/build-type
    cmake -S . -B build/build-type -G Ninja -DCMAKE_BUILD_TYPE="$type" -DCMAKE_C_COMPILER="$compiler" \
      "-DCMAKE_C_FLAGS=-march=x86-64 $option" > /dev/null
    cmake --build build/build-type --parallel 4 --target PFFFT > /dev/null
    PFFFT_REQUIRE_ISA_AUDIT=1 ctest --test-dir build/build-type -R '^check_isa_baseline$' \
      --output-on-failure --no-tests=error
  done
fi
# The line-store object: left out where CMake names an x86 processor,
# built for an AArch64 one (the sources decide the rest)
for processor in x86_64 x86-64 x86-64-v3 AMD64 i686 aarch64; do
  rm -rf build/processor-check
  cmake -S . -B build/processor-check -G Ninja -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=$processor \
    -DPFFFT_BUILD_TESTS=OFF > /dev/null
  if grep -q 'pffft_lines_tu\.c' build/processor-check/build.ninja; then built=1; else built=0; fi
  if [[ $built != $([[ $processor == aarch64 ]] && echo 1 || echo 0) ]]; then
    echo "line-store object for the processor $processor: built $built"
    exit 1
  fi
done
# The tests that take PFFFT_DISABLE_FMA from their own source (the probes of
# the ISA record's FMA part, check_isa_marker_fma_on and _off, and
# test_simd_unfused, for fused flags) under headers the build forces on
# every unit, which define and undefine it. test_simd_unfused, compiled for
# x86-64-v3, runs where the CPU has AVX2 and FMA.
if [[ $(uname -m) == x86_64 ]]; then
  fused_cpu=0
  if grep -qw avx2 /proc/cpuinfo 2> /dev/null && grep -qw fma /proc/cpuinfo; then fused_cpu=1; fi
  for header in fma_defined fma_undefined; do
    rm -rf build/fma-forced
    cmake -S . -B build/fma-forced -G Ninja -DCMAKE_BUILD_TYPE=Release \
      "-DCMAKE_C_FLAGS=-march=x86-64-v3 -include \"$PWD/tests/isa_marker/$header.h\"" > /dev/null
    cmake --build build/fma-forced --parallel 4 --target pffft_isa_marker_fma_on pffft_isa_marker_fma_off \
      test_simd_unfused > /dev/null
    ctest --test-dir build/fma-forced -R '^check_isa_marker_fma_(on|off)$' --output-on-failure --no-tests=error
    if [[ $fused_cpu == 1 ]]; then
      ctest --test-dir build/fma-forced -R '^test_simd_unfused$' --output-on-failure --no-tests=error
    else
      echo "test_simd_unfused ($header.h): skipped, built for x86-64-v3, which this CPU cannot run"
    fi
  done
fi
# pffft.c and pffft_common.c compiled by another project, without the other
# units, for a baseline with AVX2 and FMA: they link, and complex setups run
# the 256-bit kernels of the last pass, counted by the test
if [[ $(uname -m) == x86_64 ]]; then
  for compiler in gcc clang; do
    rm -rf build/direct-source
    cmake -S tests/direct_source -B build/direct-source -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_COMPILER=$compiler -DCMAKE_C_FLAGS=-march=x86-64-v3 > /dev/null
    cmake --build build/direct-source --parallel 4 > /dev/null
    if [[ $fused_cpu == 1 ]]; then
      PFFFT_TEST_REQUIRE_V3=1 PFFFT_TEST_REQUIRE_SHORT=1 ctest --test-dir build/direct-source \
        -R '^test_direct_(float|v3ri|short|short_gnu)$' --output-on-failure --no-tests=error
      PFFFT_TEST_REQUIRE_V3=1 build/direct-source/test_direct_wide --emulated | tail -1
    fi
  done
fi
# The layout pads (bench_compare.py --pads) build on Linux only.
pads=OFF
if [[ $(uname -s) == Linux ]]; then pads=ON; fi
cmake -S benchmarks -B build/bench-smoke -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DPFFFT_BENCH_PADS=$pads
cmake --build build/bench-smoke --parallel 4
ctest --test-dir build/bench-smoke --output-on-failure --no-tests=error
if [[ $pads == ON ]]; then
  # The layout check and every pad variant on this toolchain's links
  pads_tmp=$(mktemp -d)
  trap 'rm -rf "$pads_tmp"' EXIT
  python3 tools/bench_compare.py build/bench-smoke/bench_fft build/bench-smoke/bench_fft --pads \
    --sizes 96 --kinds real --operations forward --samples 1 --seconds 0.002 --output "$pads_tmp/pads.csv"
fi
# Every warning is an error here. .clang-tidy makes errors of some alone: it
# also applies where another project analyses these sources, with another
# version of clang-tidy and in other builds.
clang-tidy --quiet -p build/consumer --warnings-as-errors='*' tests/consumer/main.c
clang-tidy --quiet -p build/bench-smoke --warnings-as-errors='*' benchmarks/bench_fft.cpp
# The library's code is in headers. Clang's analyzer starts only in functions
# written in the source file itself, unless told to take those in headers too.
run-clang-tidy -quiet -j 4 -p build/quality -warnings-as-errors='*' \
  -extra-arg=-Xclang -extra-arg=-analyzer-opt-analyze-headers
# Cppcheck selects the portable GNU C implementation of the shared code.
cppcheck --project=build/quality/compile_commands.json -D__GNUC__=4 --std=c99 \
  --enable=warning,performance,portability --error-exitcode=1 -j4
# pffft_prefetch_tu.c and pffft_v3_tu.c have code only with the 8-lane
# backend (x86-64, GCC 5+)
for tu in src/pffft_prefetch_tu.c src/pffft_v3_tu.c; do
  cppcheck --project=build/quality/compile_commands.json --file-filter=$tu -D__GNUC__=5 \
    -D__x86_64__=1 --std=c99 --enable=warning,performance,portability --error-exitcode=1 -j4
done
