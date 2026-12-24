#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
#
# Usage: tests/run_emulated_cpu_tests.sh BUILD_DIR
# Use an x86-64 baseline userspace (including its static libc), GNU objdump,
# Python 3 and qemu-x86_64. Newer distro libraries can fault before main.
set -euo pipefail
qemu=${QEMU:-qemu-x86_64}

# run_cpu CONFIG CPU: the tests of one build on one emulated CPU.
run_cpu() {
  local config=$1 cpu=$2 build=$top/$1 log expected wide_log sb_log require=0
  cd "$build/tests" || return 1
  # Exercise default dispatch, then compare native and available wide
  # transforms against the independent DFT. CTest covers the full size table.
  log="$build/$cpu.log"
  if ! "$qemu" -cpu "$cpu" ./test_pffft_float > "$log" 2>&1 ||
    ! "$qemu" -cpu "$cpu" ./test_pffft_accuracy_float 1024 >> "$log" 2>&1; then
    tail -20 "$log"
    return 1
  fi
  expected="8-lane backend: not available"
  if [[ $cpu == Haswell ]]; then expected="8-lane backend: tested"; fi
  if ! grep -F "$expected" "$log"; then
    echo "Unexpected backend on $cpu ($config)"
    tail -10 "$log"
    return 1
  fi
  # The dispatch tests (their setups on fake CPUs too: below Haswell
  # none may run the 8-lane setup code), the 8-lane backend required on
  # Haswell; bounded to small setups and the rules' thresholds
  # (--emulated: CTest runs the whole matrix natively).
  wide_log="$build/$cpu-wide.log"
  if [[ $cpu == Haswell ]]; then require=1; fi
  if ! PFFFT_TEST_REQUIRE_WIDE=$require "$qemu" -cpu "$cpu" ./test_pffft_wide --emulated > "$wide_log" 2>&1; then
    tail -20 "$wide_log"
    return 1
  fi
  # Buffers in the caller's structs: the build's backend (on Haswell it
  # must include the 8-lane cases), and the four-lane scalar code.
  sb_log="$build/$cpu-struct-buffers.log"
  if ! PFFFT_TEST_REQUIRE_WIDE=$require "$qemu" -cpu "$cpu" ./test_struct_buffers > "$sb_log" 2>&1 ||
    ! "$qemu" -cpu "$cpu" ./test_struct_buffers_scalar4 >> "$sb_log" 2>&1; then
    tail -20 "$sb_log"
    return 1
  fi
  # the 4-lane transforms compiled for AVX2 and FMA: run on Haswell (a
  # positive count of sizes), never below it
  if [[ $cpu == Haswell ]]; then
    if ! grep -E "4-lane FMA transforms: tested [1-9][0-9]* REAL and [1-9][0-9]* COMPLEX sizes" "$log"; then
      echo "4-lane FMA transforms not run on $cpu ($config)"
      tail -10 "$log"
      return 1
    fi
  elif ! grep -F "4-lane FMA transforms: not available" "$log"; then
    echo "4-lane FMA transforms on $cpu ($config)"
    tail -10 "$log"
    return 1
  fi
  echo "Passed $cpu ($config)"
}

# One run, as the xargs below starts it
if [[ $1 == --run ]]; then
  top=$2
  run_cpu "$3" "$4" > "$top/$3/$4.out" 2>&1
  exit
fi

src=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$1"
top=$(cd "$1" && pwd)
configs=(plain zero-regs)
cpus=(Nehalem SandyBridge Haswell)
for config in "${configs[@]}"; do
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
done

# The builds and CPUs are independent: run them at once, then print each one's
# output whole and in order.
runs=()
for config in "${configs[@]}"; do
  for cpu in "${cpus[@]}"; do
    rm -f "$top/$config/$cpu.out"
    runs+=("$config" "$cpu")
  done
done
failed=0
printf '%s\n' "${runs[@]}" | xargs -n 2 -P "$((${#runs[@]} / 2))" "$BASH" "$0" --run "$top" || failed=1
for config in "${configs[@]}"; do
  for cpu in "${cpus[@]}"; do
    out="$top/$config/$cpu.out"
    if ! cat "$out" || ! grep -qxF "Passed $cpu ($config)" "$out"; then
      echo "Failed $cpu ($config)"
      failed=1
    fi
  done
done
exit "$failed"
