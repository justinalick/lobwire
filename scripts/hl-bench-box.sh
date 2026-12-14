#!/usr/bin/env bash
# Runs the v0.2 Hyperliquid parser measurements on a dedicated (bare-metal)
# Linux host. Run from a clone of this repository on the host itself:
#
#   scripts/bench-box.sh deps               toolchain (shared with v0.1)
#   scripts/bench-box.sh isolate            optional: isolcpus etc., then reboot
#   scripts/hl-bench-box.sh build           two GCC Release builds: portable
#                                           (simdjson kernel "fallback" on
#                                           x86-64) and -march=native
#   scripts/hl-bench-box.sh run <machine-id> <corpus-dir>
#   scripts/hl-bench-box.sh perf <machine-id> <corpus-dir>
#                                           hardware counters per parser and
#                                           channel (needs linux-tools; see
#                                           the perf phase below)
#
# <corpus-dir> is a recording from scripts/hl-record.py (messages.jsonl and
# coins.txt). It is copied to the box privately for the run and never
# committed. Results record its frame counts and SHA-256, never content.
# The committed synthetic fixtures are measured too, so anyone can rerun that
# part.
#
# Large corpus: a synthetic corpus of about 200,000 frames (LARGE_SCALE=40
# times the default fixture mix; about 200 MB of JSON, larger than any
# last-level cache on the measured machines) is generated with the committed
# generator into a git-ignored directory and run through the throughput
# benchmark only. Its shuffled rows are the cold, unmemorizable case.
# LARGE_SCALE=0 skips it.
#
# HL_LATENCY_EXTRA passes extra flags to lobwire_hl_latency (for example --dev
# when testing this script on a VM; such output is never published).
#
# Measured core: MEASURE_CPU (default 2). On Intel the frequency is fixed
# (turbo off, P-state pinned) unless FIXED_FREQ=0, as in v0.1. Results go to
# results/<machine-id>/. Nothing here records the hostname, addresses, or
# cloud account details.
set -euo pipefail

phase="${1:?usage: hl-bench-box.sh build|run|perf <machine-id> <corpus-dir>}"
cpu="${MEASURE_CPU:-2}"
runs="${RUNS:-10}"

case "${phase}" in
build)
  for kind in portable native; do
    native=OFF
    [[ "${kind}" == native ]] && native=ON
    CC=gcc CXX=g++ cmake -S . -B "build-hl-${kind}" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DLOBWIRE_NATIVE="${native}"
    cmake --build "build-hl-${kind}" --target lobwire_hl_bench lobwire_hl_latency lobwire_tests \
      lobwire_hl_differential_tests
    "build-hl-${kind}/tests/lobwire_tests" --gtest_filter='Hl*'
    "build-hl-${kind}/tests/lobwire_hl_differential_tests"
  done
  ;;

run)
  machine="${2:?usage: hl-bench-box.sh run <machine-id> <corpus-dir>}"
  corpus="$(cd "${3:?usage: hl-bench-box.sh run <machine-id> <corpus-dir>}" && pwd)"
  res="results/${machine}"
  mkdir -p "${res}"

  pstate=/sys/devices/system/cpu/intel_pstate
  if [[ "${FIXED_FREQ:-1}" == 1 && -d "${pstate}" ]]; then
    echo 1 | sudo tee "${pstate}/no_turbo" >/dev/null
    echo 100 | sudo tee "${pstate}/max_perf_pct" >/dev/null
    echo 100 | sudo tee "${pstate}/min_perf_pct" >/dev/null
    for g in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
      echo performance | sudo tee "${g}" >/dev/null
    done
  fi
  {
    echo "machine_id: ${machine}"
    echo "kernel_cmdline: $(cat /proc/cmdline)"
    echo "isolated: $(cat /sys/devices/system/cpu/isolated 2>/dev/null || echo unknown)"
    lscpu
    echo "measured_cpu: ${cpu} siblings: $(cat /sys/devices/system/cpu/cpu${cpu}/topology/thread_siblings_list)"
    echo "governor: $(cat /sys/devices/system/cpu/cpu${cpu}/cpufreq/scaling_governor 2>/dev/null || echo 'no cpufreq')"
    echo "no_turbo: $(cat ${pstate}/no_turbo 2>/dev/null || echo unknown)"
    echo "gcc: $(gcc --version | head -1)"
    echo "runs: ${runs}"
  } > "${res}/MACHINE.txt"
  {
    echo "recording: frames by channel from its session.json, content not included"
    python3 -c 'import json,sys; s=json.load(open(sys.argv[1])); print(json.dumps({k: s[k] for k in ("coins","started_utc","ended_utc","frames","bytes","frames_by_channel")}, indent=2))' \
      "${corpus}/session.json" 2>/dev/null || echo "no session.json"
    echo "messages.jsonl sha256: $(sha256sum "${corpus}/messages.jsonl" | cut -d' ' -f1)"
    echo "synthetic fixtures sha256: $(sha256sum fixtures/hyperliquid/messages.jsonl | cut -d' ' -f1)"
  } > "${res}/CORPUS.txt"

  for kind in portable native; do
    b="build-hl-${kind}/bench"
    scale="${LARGE_SCALE:-40}"
    if [[ "${scale}" != 0 && ! -f "${res}/${kind}-large/throughput.json" ]]; then
      large="build-hl-corpus-x${scale}"
      [[ -f "${large}/messages.jsonl" ]] || python3 -I scripts/gen-hl-fixtures.py \
        --books $((500 * scale)) --trades $((2250 * scale)) --bbos $((2250 * scale)) \
        --out "${large}" > /dev/null
      mkdir -p "${res}/${kind}-large"
      echo "large corpus: x${scale}, $(wc -l < "${large}/messages.jsonl") frames, sha256 $(sha256sum "${large}/messages.jsonl" | cut -d' ' -f1)" \
        > "${res}/${kind}-large/CORPUS.txt"
      LOBWIRE_HL_CORPUS="$(pwd)/${large}" taskset -c "${cpu}" "${b}/lobwire_hl_bench" \
        --benchmark_repetitions=10 --benchmark_enable_random_interleaving=true \
        --benchmark_min_time=2s \
        --benchmark_out="${res}/${kind}-large/throughput.json.tmp" --benchmark_out_format=json
      mv "${res}/${kind}-large/throughput.json.tmp" "${res}/${kind}-large/throughput.json"
    fi
    for src in recording synthetic; do
      dir="${corpus}"
      [[ "${src}" == synthetic ]] && dir="$(pwd)/fixtures/hyperliquid"
      out="${res}/${kind}-${src}"
      mkdir -p "${out}"
      # Throughput: 10 repetitions, every repetition kept, randomly
      # interleaved across parsers so drift hits lobwire and simdjson alike.
      if [[ ! -f "${out}/throughput.json" ]]; then
        LOBWIRE_HL_CORPUS="${dir}" taskset -c "${cpu}" "${b}/lobwire_hl_bench" \
          --benchmark_repetitions=10 --benchmark_enable_random_interleaving=true \
          --benchmark_min_time=1s \
          --benchmark_out="${out}/throughput.json.tmp" --benchmark_out_format=json
        mv "${out}/throughput.json.tmp" "${out}/throughput.json"
      fi
      # Latency: independent process runs, each with its own histograms.
      for r in $(seq 0 $((runs - 1))); do
        [[ -f "${out}/latency-run${r}.txt" ]] && continue
        mkdir -p "${out}/hgrm-run${r}"
        LOBWIRE_HL_CORPUS="${dir}" "${b}/lobwire_hl_latency" ${HL_LATENCY_EXTRA:-} --cpu "${cpu}" --passes 20 \
          --out "${out}/hgrm-run${r}" > "${out}/latency-run${r}.txt.tmp"
        mv "${out}/latency-run${r}.txt.tmp" "${out}/latency-run${r}.txt"
      done
    done
  done
  echo "done: ${res}"
  ;;

perf)
  # Hardware counters for one parser on one channel per process, from
  # `perf stat` over the whole process, user space only. Each process runs a
  # fixed iteration count (no Google Benchmark calibration runs, so every
  # counted parse is a reported one). Corpus load and the validation pass are
  # also counted; a setup-only process (filter matching nothing) is measured
  # in every round so its counts can be subtracted. Parsers alternate which
  # goes first by round (interleaved A/B in one session). Recording only.
  # Summarize with scripts/hl-perf-summary.py.
  machine="${2:?usage: hl-bench-box.sh perf <machine-id> <corpus-dir>}"
  corpus="$(cd "${3:?usage: hl-bench-box.sh perf <machine-id> <corpus-dir>}" && pwd)"
  rounds="${PERF_ROUNDS:-3}"
  res="results/${machine}/perf"
  mkdir -p "${res}"
  command -v perf >/dev/null || { echo "perf not found: install linux-tools-\$(uname -r)" >&2; exit 1; }
  echo -1 | sudo tee /proc/sys/kernel/perf_event_paranoid >/dev/null
  echo 0 | sudo tee /proc/sys/kernel/nmi_watchdog >/dev/null  # frees a counter

  pstate=/sys/devices/system/cpu/intel_pstate
  if [[ "${FIXED_FREQ:-1}" == 1 && -d "${pstate}" ]]; then
    echo 1 | sudo tee "${pstate}/no_turbo" >/dev/null
    echo 100 | sudo tee "${pstate}/max_perf_pct" >/dev/null
    echo 100 | sudo tee "${pstate}/min_perf_pct" >/dev/null
  fi
  {
    echo "machine_id: ${machine}"
    echo "perf: $(perf --version)"
    echo "cpu: $(lscpu | sed -n 's/^Model name: *//p')"
    echo "measured_cpu: ${cpu}"
    echo "no_turbo: $(cat ${pstate}/no_turbo 2>/dev/null || echo unknown)"
    echo "gcc: $(gcc --version | head -1)"
    echo "rounds: ${rounds}"
    echo "messages.jsonl sha256: $(sha256sum "${corpus}/messages.jsonl" | cut -d' ' -f1)"
  } > "${res}/PERF.txt"

  basic="cycles,instructions,branches,branch-misses,L1-icache-load-misses,L1-dcache-load-misses"
  # Fixed iteration counts per channel (0 all, 1 l2Book, 2 trades, 3 bbo),
  # about 8 to 10 s each on a 2.4 GHz Sapphire Rapids core.
  iters=(200 1000 800 400)
  count() {  # <out-prefix> <bench> <filter> <min_time>
    local out="$1" bench="$2" filter="$3" mt="$4"
    [[ -f "${out}-basic.csv" ]] || LOBWIRE_HL_CORPUS="${corpus}" perf stat -x, --all-user -e "${basic}" \
      -o "${out}-basic.csv" -- taskset -c "${cpu}" "${bench}" --benchmark_filter="${filter}" \
      --benchmark_min_time="${mt}" --benchmark_out="${out}-bench.json" --benchmark_out_format=json \
      >/dev/null 2>"${out}.log" || true
    [[ -f "${out}-topdown.csv" ]] || LOBWIRE_HL_CORPUS="${corpus}" perf stat -x, --all-user -M TopdownL1 \
      -o "${out}-topdown.csv" -- taskset -c "${cpu}" "${bench}" --benchmark_filter="${filter}" \
      --benchmark_min_time="${mt}" >/dev/null 2>>"${out}.log" || true
  }
  for r in $(seq 0 $((rounds - 1))); do
    for kind in native portable; do
      b="build-hl-${kind}/bench/lobwire_hl_bench"
      count "${res}/${kind}-setup-r${r}" "${b}" '^none$' 1x
      for ch in 1 2 3 0; do
        order=(Lobwire Simdjson)
        (( r % 2 == 1 )) && order=(Simdjson Lobwire)
        for p in "${order[@]}"; do
          count "${res}/${kind}-${p,,}-ch${ch}-r${r}" "${b}" "^BM_${p}/channel:${ch}\$" "${iters[$ch]}x"
        done
      done
    done
  done
  echo "done: ${res}"
  ;;

*)
  echo "unknown phase ${phase}" >&2; exit 2 ;;
esac
