#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
#
# Usage: tests/run_emulated_cpu_tests.sh BUILD_DIR
# Use an x86-64 baseline userspace (including its static libc), GNU objdump,
# Python 3 and qemu-x86_64. Newer distro libraries can fault before main.
set -euo pipefail
src=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$1"
top=$(cd "$1" && pwd)
qemu=${QEMU:-qemu-x86_64}

for config in plain zero-regs; do
  flags="-march=x86-64"
  if [[ $config == zero-regs ]]; then
    # Compiler-generated register clearing must also obey the CPU check.
    flags+=" -fzero-call-used-regs=all"
  fi
  build="$top/$config"
  cmake -S "$src" -B "$build" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS="$flags" -DCMAKE_EXE_LINKER_FLAGS=-static
  cmake --build "$build" --parallel --target test_pffft_float test_pffft_accuracy_float \
    test_struct_buffers test_struct_buffers_scalar4 test_pffft_wide
  ctest --test-dir "$build" -R '^check_isa_baseline$' --output-on-failure --no-tests=error

  cd "$build/tests"
  for cpu in Nehalem SandyBridge Haswell; do
    # Exercise default dispatch, then compare native and available wide
    # transforms against the independent DFT. CTest covers the full size table.
    log="$build/$cpu.log"
    if ! "$qemu" -cpu "$cpu" ./test_pffft_float > "$log" 2>&1 ||
      ! "$qemu" -cpu "$cpu" ./test_pffft_accuracy_float 1024 >> "$log" 2>&1; then
      tail -20 "$log"
      exit 1
    fi
    expected="8-lane backend: not available"
    if [[ $cpu == Haswell ]]; then expected="8-lane backend: tested"; fi
    if ! grep -F "$expected" "$log"; then
      echo "Unexpected backend on $cpu ($config)"
      tail -10 "$log"
      exit 1
    fi
    # The dispatch tests (their setups on fake CPUs too: below Haswell
    # none may run the 8-lane setup code), the 8-lane backend required on
    # Haswell; bounded to small setups and the rules' thresholds
    # (--emulated: CTest runs the whole matrix natively).
    wide_log="$build/$cpu-wide.log"
    require=0
    if [[ $cpu == Haswell ]]; then require=1; fi
    if ! PFFFT_TEST_REQUIRE_WIDE=$require "$qemu" -cpu "$cpu" ./test_pffft_wide --emulated > "$wide_log" 2>&1; then
      tail -20 "$wide_log"
      exit 1
    fi
    # Buffers in the caller's structs: the build's backend (on Haswell it
    # must include the 8-lane cases), and the four-lane scalar code.
    sb_log="$build/$cpu-struct-buffers.log"
    require=0
    if [[ $cpu == Haswell ]]; then require=1; fi
    if ! PFFFT_TEST_REQUIRE_WIDE=$require "$qemu" -cpu "$cpu" ./test_struct_buffers > "$sb_log" 2>&1 ||
      ! "$qemu" -cpu "$cpu" ./test_struct_buffers_scalar4 >> "$sb_log" 2>&1; then
      tail -20 "$sb_log"
      exit 1
    fi
    # the 4-lane transforms compiled for AVX2 and FMA: run on Haswell (a
    # positive count of sizes), never below it
    if [[ $cpu == Haswell ]]; then
      if ! grep -E "4-lane FMA transforms: tested [1-9][0-9]* REAL and [1-9][0-9]* COMPLEX sizes" "$log"; then
        echo "4-lane FMA transforms not run on $cpu ($config)"
        tail -10 "$log"
        exit 1
      fi
    elif ! grep -F "4-lane FMA transforms: not available" "$log"; then
      echo "4-lane FMA transforms on $cpu ($config)"
      tail -10 "$log"
      exit 1
    fi
    echo "Passed $cpu ($config)"
  done
done
