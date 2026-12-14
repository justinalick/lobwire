#!/usr/bin/env bash
# Runs the v0.3 Binance SBE decoder measurements on a dedicated (bare-metal)
# Linux host. Run from a clone of this repository on the host itself:
#
#   scripts/bench-box.sh deps                 toolchain (shared with v0.1)
#   scripts/binance-bench-box.sh deps         adds a Java runtime for sbe-tool
#   scripts/binance-bench-box.sh build        GCC Release builds, portable and
#                                             -march=native, plus the tests
#   scripts/binance-bench-box.sh run <machine-id>
#
# v0.3 uses the committed synthetic fixtures only (no recordings), so anyone
# can rerun every number this script produces.
#
# Interleaving: throughput runs lobwire and sbe-tool as one Google Benchmark
# process with --benchmark_enable_random_interleaving, so the baseline is
# rerun in the same session, in random order, every repetition. Latency
# alternates which decoder goes first per frame pass (see sbe_latency.cpp),
# over RUNS independent processes.
#
# Large corpus: after the fixture runs, a synthetic corpus of LARGE_FRAMES
# frames (default 10^6, about 190 MB of frames, larger than any last-level
# cache on the measured machines) is generated with the committed generator
# into a git-ignored directory and run through the throughput benchmark too.
# Its shuffled rows are the cold, unmemorizable case. LARGE_FRAMES=0 skips it.
#
# BINANCE_LATENCY_EXTRA passes extra flags to lobwire_binance_latency (for
# example --dev when testing this script on a VM; such output is never
# published).
#
# Measured core: MEASURE_CPU (default 2). On Intel the frequency is fixed
# (turbo off, P-state pinned) unless FIXED_FREQ=0, as in v0.1 and v0.2.
# Results go to results/<machine-id>/. Nothing here records the hostname,
# addresses, or cloud account details.
set -euo pipefail

phase="${1:?usage: binance-bench-box.sh deps|build|run <machine-id>}"
cpu="${MEASURE_CPU:-2}"
runs="${RUNS:-10}"

case "${phase}" in
deps)
  command -v java >/dev/null || sudo apt-get install -y openjdk-17-jre-headless
  java -version
  ;;

build)
  for kind in portable native; do
    native=OFF
    [[ "${kind}" == native ]] && native=ON
    CC=gcc CXX=g++ cmake -S . -B "build-bn-${kind}" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DLOBWIRE_NATIVE="${native}"
    cmake --build "build-bn-${kind}" --target lobwire_binance_bench lobwire_binance_latency \
      lobwire_binance_tests lobwire_binance_differential_tests
    "build-bn-${kind}/tests/lobwire_binance_tests"
    "build-bn-${kind}/tests/lobwire_binance_differential_tests"
  done
  ;;

run)
  machine="${2:?usage: binance-bench-box.sh run <machine-id>}"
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
    echo "java: $(java -version 2>&1 | head -1)"
    echo "frames.hex sha256: $(sha256sum fixtures/binance/frames.hex | cut -d' ' -f1)"
    echo "runs: ${runs}"
  } > "${res}/MACHINE.txt"

  for kind in portable native; do
    b="build-bn-${kind}/bench"
    out="${res}/${kind}"
    mkdir -p "${out}"
    if [[ ! -f "${out}/throughput.json" ]]; then
      taskset -c "${cpu}" "${b}/lobwire_binance_bench" \
        --benchmark_repetitions=20 --benchmark_enable_random_interleaving=true --benchmark_min_time=0.5s \
        --benchmark_out="${out}/throughput.json.tmp" --benchmark_out_format=json
      mv "${out}/throughput.json.tmp" "${out}/throughput.json"
    fi
    large_n="${LARGE_FRAMES:-1000000}"
    if [[ "${large_n}" != 0 && ! -f "${out}/throughput-large.json" ]]; then
      large="build-bn-corpus-${large_n}"
      [[ -f "${large}/frames.hex" ]] || python3 -I scripts/gen-binance-fixtures.py \
        --frames "${large_n}" --out "${large}" > /dev/null
      echo "large corpus: ${large_n} frames, frames.hex sha256 $(sha256sum "${large}/frames.hex" | cut -d' ' -f1)" \
        >> "${out}/CORPUS-large.txt"
      LOBWIRE_BINANCE_CORPUS="$(pwd)/${large}" taskset -c "${cpu}" "${b}/lobwire_binance_bench" \
        --benchmark_repetitions=10 --benchmark_enable_random_interleaving=true --benchmark_min_time=2s \
        --benchmark_out="${out}/throughput-large.json.tmp" --benchmark_out_format=json
      mv "${out}/throughput-large.json.tmp" "${out}/throughput-large.json"
    fi
    for r in $(seq 0 $((runs - 1))); do
      [[ -f "${out}/latency-run${r}.txt" ]] && continue
      mkdir -p "${out}/hgrm-run${r}"
      "${b}/lobwire_binance_latency" ${BINANCE_LATENCY_EXTRA:-} --cpu "${cpu}" --passes 2000 \
        --out "${out}/hgrm-run${r}" > "${out}/latency-run${r}.txt.tmp"
      mv "${out}/latency-run${r}.txt.tmp" "${out}/latency-run${r}.txt"
    done
  done
  echo "done: ${res}"
  ;;

*)
  echo "unknown phase ${phase}" >&2; exit 2 ;;
esac
