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
#
# <corpus-dir> is a recording from scripts/hl-record.py (messages.jsonl and
# coins.txt). It is copied to the box privately for the run and never
# committed. Results record its frame counts and SHA-256, never content.
# The committed synthetic fixtures are measured too, so anyone can rerun that
# part.
#
# HL_LATENCY_EXTRA passes extra flags to lobwire_hl_latency (for example --dev
# when testing this script on a VM; such output is never published).
#
# Measured core: MEASURE_CPU (default 2). On Intel the frequency is fixed
# (turbo off, P-state pinned) unless FIXED_FREQ=0, as in v0.1. Results go to
# results/<machine-id>/. Nothing here records the hostname, addresses, or
# cloud account details.
set -euo pipefail

phase="${1:?usage: hl-bench-box.sh build|run <machine-id> <corpus-dir>}"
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
    for src in recording synthetic; do
      dir="${corpus}"
      [[ "${src}" == synthetic ]] && dir="$(pwd)/fixtures/hyperliquid"
      out="${res}/${kind}-${src}"
      mkdir -p "${out}"
      # Throughput: 10 repetitions, every repetition kept.
      if [[ ! -f "${out}/throughput.json" ]]; then
        LOBWIRE_HL_CORPUS="${dir}" taskset -c "${cpu}" "${b}/lobwire_hl_bench" \
          --benchmark_repetitions=10 --benchmark_min_time=1s \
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

*)
  echo "unknown phase ${phase}" >&2; exit 2 ;;
esac
