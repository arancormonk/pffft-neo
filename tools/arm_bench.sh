#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
#
# Depth-first threshold sweep of the 4-lane transforms on this machine, for
# the Arm benchmark workflow (.github/workflows/arm-bench.yml) and any Linux
# host. Records the machine, builds benchmarks/ once per threshold, times
# each build against breadth first with tools/bench_compare.py (one CSV per
# kind and size), records the schedule of every case with fft_accuracy and
# writes a report (tools/arm_bench_report.py).
#
# usage: tools/arm_bench.sh OUTDIR
#
# OUTDIR must not exist; it receives only results and machine data (no
# build trees). Settings come from the environment:
#   BENCH_COMPILER    gcc (default) or clang
#   BENCH_KINDS       complex (default) and/or real
#   BENCH_OPERATIONS  bench_fft operations (default: the eight transform modes)
#   BENCH_SIZES       transform sizes, 16 to 4194304 (default: see below)
#   BENCH_MIN_BYTES   thresholds V, each built with
#                     -DPFFFT_DEPTH_FIRST_MIN_BYTES=V (default: 0)
#   BENCH_DEFAULT     1: also time the default build (default 1)
#   BENCH_AA          1: also time breadth first against itself (default 1)
#   BENCH_SAMPLES     paired samples per case, 1 to 20 (default 5)
#   BENCH_SECONDS     seconds per sample, a decimal above 0 up to 1 (default 0.05)
#   BENCH_CPU         the CPU to run the timings on (taskset), or empty
#   BENCH_JOBS        parallel build jobs, 1 to 256 (default: the available CPUs, at most 256)
# The breadth-first build ("bf") has the depth-first schedule compiled in
# with a threshold above every buffer, so that it differs from the others
# only in that constant. The Arm CPU class that the library finds and the
# CPU lists and MIDRs of sysfs are recorded before the timing
# (cpu-start.txt) and after it (cpu-end.txt), and the run fails if they
# differ; a change between those points that is undone by the end, such as
# a CPU going offline and back, is not seen: the CPUs are not checked per
# sample. Every build has four lanes (the 8-lane x86
# backend, with a threshold of its own, is left out), and the report
# requires them in every case.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
die() {
  echo "arm_bench.sh: $*" >&2
  exit 2
}

[ $# -eq 1 ] || die "usage: tools/arm_bench.sh OUTDIR"
out=$1
[ ! -e "$out" ] || die "$out exists"
# the output directory and its status first, so that a failed check is
# recorded there too
mkdir -p "$out/timing" "$out/schedule"
work=
# the step running, in status.txt too, which says where a run that was
# stopped from outside got to
at() {
  step=$1
  echo "stopped in step: $step" > "$out/status.txt"
}
at settings
# status.txt says "complete" only once the report is written (the last
# step does that); any other exit, a signal included, leaves the step it
# stopped in, and a failed build's log is kept
finished=0
finish() {
  local rc=$?
  if [ "$finished" != 1 ]; then
    echo "failed in step: $step (exit status $rc)" > "$out/status.txt"
  fi
  if [ -n "$work" ]; then
    rm -rf "$work"
  fi
}
trap finish EXIT
trap 'exit 143' TERM
trap 'exit 130' INT

all_ops="forward backward ordered-forward ordered-backward inplace-forward inplace-backward inplace-ordered-forward inplace-ordered-backward"
default_sizes="2048 4096 8192 16384 24576 32768 48000 49152 65536 98304 131072 196608 262144 393216 524288 786432 1048576 1572864 2097152"
compiler=${BENCH_COMPILER:-gcc}
# each list whitespace-separated, over any number of lines (read -d '' reads
# to the end and then returns 1)
IFS=$' \t\n' read -r -d '' -a kinds <<< "${BENCH_KINDS:-complex}" || true
IFS=$' \t\n' read -r -d '' -a ops <<< "${BENCH_OPERATIONS:-$all_ops}" || true
IFS=$' \t\n' read -r -d '' -a sizes <<< "${BENCH_SIZES:-$default_sizes}" || true
IFS=$' \t\n' read -r -d '' -a min_bytes <<< "${BENCH_MIN_BYTES:-0}" || true
with_default=${BENCH_DEFAULT:-1}
with_aa=${BENCH_AA:-1}
samples=${BENCH_SAMPLES:-5}
seconds=${BENCH_SECONDS:-0.05}
cpu=${BENCH_CPU:-}
jobs=${BENCH_JOBS:-$(n=$(nproc) && echo $((n > 256 ? 256 : n)))}

# the settings, checked before anything runs
case $compiler in
  gcc) cc=gcc cxx=g++ ;;
  clang) cc=clang cxx=clang++ ;;
  *) die "BENCH_COMPILER must be gcc or clang" ;;
esac
uint() { [[ $1 =~ ^(0|[1-9][0-9]{0,12})$ ]]; }
flag() { [[ $1 == 0 || $1 == 1 ]]; }
[ ${#kinds[@]} -ge 1 ] && [ ${#kinds[@]} -le 2 ] || die "BENCH_KINDS: one or two kinds"
for k in "${kinds[@]}"; do
  [[ $k == complex || $k == real ]] || die "BENCH_KINDS: complex or real, not $k"
done
[ ${#ops[@]} -ge 1 ] || die "BENCH_OPERATIONS: at least one"
for o in "${ops[@]}"; do
  [[ " $all_ops reorder zconv pipeline " == *" $o "* ]] || die "BENCH_OPERATIONS: unknown operation $o"
done
[ ${#sizes[@]} -ge 1 ] && [ ${#sizes[@]} -le 40 ] || die "BENCH_SIZES: 1 to 40 sizes"
for n in "${sizes[@]}"; do
  uint "$n" && [ "$n" -ge 16 ] && [ "$n" -le 4194304 ] || die "BENCH_SIZES: $n is not a size from 16 to 4194304"
done
[ ${#min_bytes[@]} -ge 1 ] && [ ${#min_bytes[@]} -le 4 ] || die "BENCH_MIN_BYTES: 1 to 4 values"
for v in "${min_bytes[@]}"; do
  uint "$v" || die "BENCH_MIN_BYTES: $v is not an unsigned decimal of at most 13 digits"
done
flag "$with_default" || die "BENCH_DEFAULT must be 0 or 1"
flag "$with_aa" || die "BENCH_AA must be 0 or 1"
uint "$samples" && [ "$samples" -ge 1 ] && [ "$samples" -le 20 ] || die "BENCH_SAMPLES: 1 to 20"
[[ ${#seconds} -le 20 && $seconds =~ ^(0?\.[0-9]+|1|1\.0+)$ && ! $seconds =~ ^0?\.0+$ ]] ||
  die "BENCH_SECONDS: a decimal above 0 up to 1"
[ -z "$cpu" ] || uint "$cpu" || die "BENCH_CPU: a CPU number"
[ -z "$cpu" ] || command -v taskset > /dev/null || die "BENCH_CPU needs taskset"
uint "$jobs" && [ "$jobs" -ge 1 ] && [ "$jobs" -le 256 ] || die "BENCH_JOBS: 1 to 256"
for t in "$cc" "$cxx" cmake python3; do
  command -v "$t" > /dev/null || die "$t is needed"
done
# every list without repeats (each case writes files of its own)
unique() {
  local name=$1 seen=" " v
  shift
  for v in "$@"; do
    [[ $seen != *" $v "* ]] || die "$name: $v given twice"
    seen+="$v "
  done
}
unique BENCH_KINDS "${kinds[@]}"
unique BENCH_OPERATIONS "${ops[@]}"
unique BENCH_SIZES "${sizes[@]}"
unique BENCH_MIN_BYTES "${min_bytes[@]}"

# n is a size of the library for kind: 16 (complex) or 32 (real) times 2^a 3^b 5^c
valid() {
  local n=$1 unit=16 p
  [ "$2" = complex ] || unit=32
  ((n % unit == 0)) || return 1
  n=$((n / unit))
  for p in 2 3 5; do
    while ((n % p == 0)); do n=$((n / p)); done
  done
  ((n == 1))
}
for n in "${sizes[@]}"; do
  ok=0
  for k in "${kinds[@]}"; do
    if valid "$n" "$k"; then ok=1; fi
  done
  [ $ok = 1 ] || die "BENCH_SIZES: $n is not a size of the library for ${kinds[*]}"
done

work=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/arm-bench.XXXXXX")

at "machine"
{
  echo "commit: $(git -C "$root" rev-parse HEAD 2> /dev/null || echo unknown)"
  echo "system: $(uname -srm)"
  echo "cpus available: $(nproc)"
  echo "compiler: $("$cc" --version | head -n 1)"
  echo "c++ compiler: $("$cxx" --version | head -n 1)"
  echo "cmake: $(cmake --version | head -n 1)"
  echo "settings: compiler=$compiler kinds=${kinds[*]} operations=${ops[*]} sizes=${sizes[*]}" \
    "min_bytes=${min_bytes[*]} default=$with_default aa=$with_aa samples=$samples seconds=$seconds cpu=${cpu:-none}" \
    "jobs=$jobs"
  if command -v taskset > /dev/null; then
    echo "affinity: $(taskset -pc $$ | sed 's/.*: //')"
  fi
  echo "== lscpu"
  lscpu 2> /dev/null || echo "(no lscpu)"
  echo "== /proc/cpuinfo (selected fields)"
  grep -E '^(processor|BogoMIPS|Features|CPU implementer|CPU architecture|CPU variant|CPU part|CPU revision|model name|cpu MHz|cache size)[[:space:]]*:' \
    /proc/cpuinfo 2> /dev/null || echo "(no /proc/cpuinfo)"
  echo "== /sys/devices/system/cpu"
  for f in possible present online; do
    echo "$f: $(cat "/sys/devices/system/cpu/$f" 2> /dev/null || echo missing)"
  done
  for d in /sys/devices/system/cpu/cpu[0-9]*; do
    for r in midr_el1 revidr_el1; do
      echo "$(basename "$d") $r: $(cat "$d/regs/identification/$r" 2> /dev/null || echo missing)"
    done
  done
  for d in /sys/devices/system/cpu/cpu0/cache/index[0-9]*; do
    [ -d "$d" ] || continue
    echo "cpu0 $(basename "$d"): level $(cat "$d/level" 2> /dev/null) $(cat "$d/type" 2> /dev/null)" \
      "$(cat "$d/size" 2> /dev/null) shared with $(cat "$d/shared_cpu_list" 2> /dev/null)"
  done
} > "$out/machine.txt"

# the builds: label, then the C flags
labels=(bf)
declare -A cflags=([bf]=-DPFFFT_DEPTH_FIRST_MIN_BYTES=1099511627776)
for v in "${min_bytes[@]}"; do
  labels+=("df$v")
  cflags["df$v"]=-DPFFFT_DEPTH_FIRST_MIN_BYTES=$v
done
if [ "$with_default" = 1 ]; then
  labels+=(default)
  cflags[default]=
fi
for label in "${labels[@]}"; do
  at "build $label"
  if ! cmake -S "$root/benchmarks" -B "$work/$label" -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER="$cc" \
    -DPFFFT_ENABLE_WIDE_DISPATCH=OFF \
    -DCMAKE_CXX_COMPILER="$cxx" "-DCMAKE_C_FLAGS=${cflags[$label]}" > "$work/$label.log" 2>&1 ||
    ! cmake --build "$work/$label" --parallel "$jobs" >> "$work/$label.log" 2>&1; then
    cp "$work/$label.log" "$out/build-$label.log"
    cat "$out/build-$label.log" >&2
    exit 1
  fi
done
# the CPUs as the library and sysfs see them
cpu_state() {
  "$work/bf/fft_accuracy" --sizes 16 --kinds complex --seeds 1 --hash-only --backends auto | grep '^# arm_class='
  local f d
  for f in possible present online; do
    echo "$f: $(cat "/sys/devices/system/cpu/$f" 2> /dev/null || echo missing)"
  done
  for d in /sys/devices/system/cpu/cpu[0-9]*; do
    echo "$(basename "$d"): $(cat "$d/regs/identification/midr_el1" 2> /dev/null || echo missing)"
  done
}
at "cpus at the start"
cpu_state > "$out/cpu-start.txt"
at "smoke tests"
ctest --test-dir "$work/bf" --output-on-failure --no-tests=error > "$out/smoke.txt"

# the schedule of every case in every build
csv() {
  local IFS=,
  echo "$*"
}
for label in "${labels[@]}"; do
  at "schedule $label"
  "$work/$label/fft_accuracy" --backends auto --kinds "$(csv "${kinds[@]}")" --sizes "$(csv "${sizes[@]}")" \
    --seeds 1 --hash-only > "$out/schedule/$label.csv"
done

pin=()
if [ -n "$cpu" ]; then
  pin=(taskset -c "$cpu")
fi
# time cand against base, one bench_compare run per kind and size
compare() {
  local base=$1 cand=$2 base_label=$3 cand_label=$4 k n
  for k in "${kinds[@]}"; do
    for n in "${sizes[@]}"; do
      valid "$n" "$k" || continue
      at "timing $base_label $cand_label $k $n"
      "${pin[@]}" python3 "$root/tools/bench_compare.py" "$work/$base/bench_fft" "$work/$cand/bench_fft" \
        --labels "$base_label" "$cand_label" --kinds "$k" --sizes "$n" --operations "${ops[@]}" \
        --samples "$samples" --seconds "$seconds" --output "$out/timing/$base_label-$cand_label-$k-$n.csv" \
        >> "$out/timing/$base_label-$cand_label.txt"
    done
  done
}
# what the timing must hold, for the report: the comparisons, cases and
# samples
comparisons=()
for v in "${min_bytes[@]}"; do comparisons+=("bf df$v"); done
if [ "$with_aa" = 1 ]; then comparisons+=("bf bf2"); fi
if [ "$with_default" = 1 ]; then comparisons+=("bf default"); fi
{
  echo "min_bytes ${min_bytes[*]}"
  echo "kinds ${kinds[*]}"
  echo "sizes ${sizes[*]}"
  echo "operations ${ops[*]}"
  echo "samples $samples"
  echo "default $with_default"
  for c in "${comparisons[@]}"; do echo "comparison $c"; done
} > "$out/expected.txt"

start=$(date +%s)
for v in "${min_bytes[@]}"; do
  compare bf "df$v" bf "df$v"
done
if [ "$with_aa" = 1 ]; then
  compare bf bf bf bf2
fi
if [ "$with_default" = 1 ]; then
  compare bf default bf default
fi
echo "timing: $(($(date +%s) - start)) s" >> "$out/machine.txt"
at "cpus at the end"
cpu_state > "$out/cpu-end.txt"
if ! cmp -s "$out/cpu-start.txt" "$out/cpu-end.txt"; then
  echo "arm_bench.sh: the CPUs changed during the run:" >&2
  diff "$out/cpu-start.txt" "$out/cpu-end.txt" >&2 || true
  exit 1
fi

at "report"
python3 "$root/tools/arm_bench_report.py" "$out" > "$out/report.txt"
cat "$out/report.txt"
finished=1
echo complete > "$out/status.txt"
