#!/usr/bin/env bash
# Runs the v0.5 wire-to-book pipeline measurements on a dedicated (bare-metal)
# Linux host. Run from a clone of this repository on the host itself:
#
#   scripts/bench-box.sh deps                   toolchain (shared with v0.1)
#   scripts/itch-bench-box.sh deps              Java runtime (CMake runs
#                                               sbe-tool at configure time)
#   scripts/pipeline-bench-box.sh build         GCC Release build and tests
#   scripts/pipeline-bench-box.sh estimate      expected wall time (and cost
#                                               with PRICE_PER_HOUR)
#   scripts/pipeline-bench-box.sh run <machine-id>   prints the estimate first
#
# What a run does:
#   1. Book benchmark (lobwire Book vs itchcpp BookManager) on the large
#      synthetic corpus, BOOK_REPS repetitions, random interleaving.
#   2. Optional sample-file book check (ITCH_SAMPLE, as in itch-bench-box.sh):
#      only PASS or FAIL is written to results/.
#   3. Rate sweep: for each rate in RATES (datagrams/s), RUNS rounds, each
#      round running fused and split back to back in alternating order
#      (interleaved A/B in one session). One pipeline process per run, fed by
#      lobwire_itch_udp_send over loopback. A run that loses a datagram ends
#      and is recorded as failed: its percentiles are kept for diagnosis but
#      never published as latency.
#   4. File-clock replay: the same at SPEEDUPS (the file's own ITCH
#      timestamps divided by each factor), on the sample file if given, else
#      on the synthetic corpus (whose timestamps are generated, not real).
#
# Cores (distinct physical cores; check thread_siblings_list in MACHINE.txt):
#   SEND_CPU (default 2), RX_CPU (4), BOOK_CPU (6). On Intel the frequency is
#   fixed (turbo off, P-state pinned) unless FIXED_FREQ=0.
# Loopback socket buffer: RCVBUF bytes (default 8 MiB); net.core.rmem_max is
# raised to match, and the granted size is recorded with each run.
#
# Results go to results/<machine-id>/pipeline/. Nothing here records the
# hostname, addresses, or cloud account details. QUICK=1 runs one round at
# one rate, to test the script; never published.
set -euo pipefail

phase="${1:?usage: pipeline-bench-box.sh build|estimate|run <machine-id>}"
runs="${RUNS:-5}"
rates="${RATES:-10000 25000 50000 100000 200000}"
speedups="${SPEEDUPS:-1 10}"
book_reps="${BOOK_REPS:-10}"
send_cpu="${SEND_CPU:-2}"
rx_cpu="${RX_CPU:-4}"
book_cpu="${BOOK_CPU:-6}"
rcvbuf="${RCVBUF:-8388608}"
large_n="${LARGE_ORDERS:-5000000}"
large="build-itch-corpus-${large_n}.bin"
b="build-pipeline/bench"
if [[ "${QUICK:-0}" == 1 ]]; then runs=1; rates="${rates%% *}"; speedups="${speedups%% *}"; book_reps=1; fi

# Wall-time estimate: each run lasts datagrams / rate seconds plus about 1.5 s
# of process start, calibration (0.25 s) and sender start delay (0.2 s). The
# datagram count comes from the sender's --pack-only when the build and the
# corpus exist; otherwise from the 2026-12-16 container figure of about 41
# messages per 1,472-byte datagram and 1.0 message per order event. A
# file-clock replay lasts its timetable (the sender prints it with
# --pack-only --speedup), with quiet gaps cut to 1 ms each, so a replay of
# N datagrams is never longer than N ms; before the file exists that bound is
# used. The book benchmark is about 12 s per repetition on 5M orders.
estimate() {
  local dg
  if [[ -x "${b}/lobwire_itch_udp_send" && -f "${large}" ]]; then
    dg="$("${b}/lobwire_itch_udp_send" --file "${large}" --pack-only | awk '{print $2}')"
  else
    dg=$(( large_n / 41 ))
  fi
  local nr ns
  nr="$(wc -w <<< "${rates}")"
  ns="$(wc -w <<< "${speedups}")"
  local clock="${large}" clock_secs=0 x t
  [[ -n "${ITCH_SAMPLE:-}" && -f "data/itch/${ITCH_SAMPLE%.gz}.head" ]] && clock="data/itch/${ITCH_SAMPLE%.gz}.head"
  for x in ${speedups}; do
    if [[ -x "${b}/lobwire_itch_udp_send" && -f "${clock}" ]]; then
      t="$("${b}/lobwire_itch_udp_send" --file "${clock}" --speedup "${x}" --pack-only | sed -n 's/.*timetable_s \([0-9.]*\).*/\1/p')"
    else
      t="$(awk -v d="${dg}" 'BEGIN { printf "%.0f", d / 1000 }')"  # the 1 ms gap cap bound
    fi
    clock_secs="$(awk -v a="${clock_secs}" -v t="${t}" 'BEGIN { printf "%.1f", a + t + 1.5 }')"
  done
  local secs
  secs="$(awk -v dg="${dg}" -v rates="${rates}" -v runs="${runs}" -v cs="${clock_secs}" -v br="${book_reps}" 'BEGIN {
    n = split(rates, r, " "); s = 0
    for (i = 1; i <= n; i++) s += (dg / r[i] + 1.5) * 2 * runs
    s += cs * 2 * runs
    s += br * 12 + 90
    printf "%d", s }')"
  echo "estimate: RATES='${rates}' RUNS=${runs} SPEEDUPS='${speedups}' corpus ${large_n} orders (${dg} datagrams)"
  echo "  ${nr} rates x 2 modes x ${runs} rounds; ${ns} file-clock speedups x 2 modes x ${runs} rounds on ${clock} (${clock_secs} s per run)"
  echo "  about $(( secs / 60 )) min after the build"
  if [[ -n "${PRICE_PER_HOUR:-}" ]]; then
    awk -v s="${secs}" -v p="${PRICE_PER_HOUR}" \
      'BEGIN { printf "  about $%.2f for this box at $%s/hour, plus boot and build time\n", s / 3600 * p, p }'
  else
    echo "  set PRICE_PER_HOUR (this box's spot price) to print a cost"
  fi
}

# One pipeline run: <out-file> <mode> <licensed 0|1> <sender args...>. Never
# fails the script. For a licensed sample file the pipeline hides every count
# and the sender's output (counts) stays on the box under data/itch/.
one() {
  local out="$1" mode="$2" licensed="$3"
  shift 3
  local hide="" sender_out="${out%.txt}.sender.txt"
  if [[ "${licensed}" == 1 ]]; then
    hide="--hide-counts"
    sender_out="data/itch/$(basename "${out%.txt}").sender.txt"
  fi
  [[ -f "${out}" ]] && return 0
  local log="${out}.tmp"
  "${b}/lobwire_itch_pipeline" --mode "${mode}" --rx-cpu "${rx_cpu}" --book-cpu "${book_cpu}" \
    --rcvbuf "${rcvbuf}" --timeout-s 120 --label "$(basename "${out}" .txt)" --csv "${res}/summary.csv" \
    ${hide} ${PIPELINE_EXTRA:-} > "${log}" 2>&1 &
  local pid=$!
  local port=""
  for _ in $(seq 200); do
    port="$(sed -n 's/^listening on port \([0-9]*\).*/\1/p' "${log}" 2>/dev/null || true)"
    [[ -n "${port}" ]] && break
    sleep 0.05
  done
  if [[ -z "${port}" ]]; then
    kill "${pid}" 2>/dev/null || true
    mv "${log}" "${out}"
    return 0
  fi
  "${b}/lobwire_itch_udp_send" --port "${port}" --cpu "${send_cpu}" "$@" > "${sender_out}" 2>&1 || true
  wait "${pid}" || true
  mv "${log}" "${out}"
}

case "${phase}" in
estimate)
  estimate
  ;;

build)
  command -v java >/dev/null || {
    echo "no java: run scripts/itch-bench-box.sh deps first (CMake needs Java 17+)" >&2
    exit 1
  }
  CC=gcc CXX=g++ cmake -S . -B build-pipeline -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build build-pipeline --target lobwire_itch_pipeline lobwire_itch_udp_send lobwire_itch_udp_recv \
    lobwire_itch_book_bench lobwire_itch_book_check lobwire_feed_tests lobwire_itch_book_tests
  build-pipeline/tests/lobwire_feed_tests
  build-pipeline/tests/lobwire_itch_book_tests
  ;;

run)
  machine="${2:?usage: pipeline-bench-box.sh run <machine-id>}"
  res="results/${machine}/pipeline"
  mkdir -p "${res}"
  [[ -f "${large}" ]] || python3 -I scripts/gen-itch-fixtures.py --orders "${large_n}" \
    --binaryfile "${large}" --no-text > /dev/null
  estimate

  pstate=/sys/devices/system/cpu/intel_pstate
  if [[ "${FIXED_FREQ:-1}" == 1 && -d "${pstate}" ]]; then
    echo 1 | sudo tee "${pstate}/no_turbo" >/dev/null
    echo 100 | sudo tee "${pstate}/max_perf_pct" >/dev/null
    echo 100 | sudo tee "${pstate}/min_perf_pct" >/dev/null
    for g in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
      echo performance | sudo tee "${g}" >/dev/null
    done
  fi
  sudo sysctl -q -w net.core.rmem_max="${rcvbuf}" || true

  sample=""
  if [[ -n "${ITCH_SAMPLE:-}" ]]; then
    sample="data/itch/${ITCH_SAMPLE%.gz}.head"
    [[ -f "${sample}" ]] || scripts/fetch-itch-sample.sh "${ITCH_SAMPLE}" \
      --head-bytes "${SAMPLE_BYTES:-1073741824}"
    if "${b}/lobwire_itch_book_check" "${sample}" > data/itch/book-check.log 2>&1; then
      echo "PASS: lobwire's Book and itchcpp's BookManager agree on every chunk's best levels and the final book for the first ${SAMPLE_BYTES:-1073741824} bytes of ${ITCH_SAMPLE}" > "${res}/SAMPLE-BOOK-CHECK.txt"
    else
      echo "FAIL: see data/itch/book-check.log on the box (not published)" > "${res}/SAMPLE-BOOK-CHECK.txt"
      sample=""
    fi
  fi

  {
    echo "machine_id: ${machine}"
    echo "kernel_cmdline: $(cat /proc/cmdline)"
    echo "isolated: $(cat /sys/devices/system/cpu/isolated 2>/dev/null || echo unknown)"
    lscpu
    for c in "${send_cpu}" "${rx_cpu}" "${book_cpu}"; do
      echo "cpu ${c} siblings: $(cat /sys/devices/system/cpu/cpu${c}/topology/thread_siblings_list)"
    done
    echo "roles: sender ${send_cpu}, receive ${rx_cpu}, book ${book_cpu}"
    echo "governor: $(cat /sys/devices/system/cpu/cpu${rx_cpu}/cpufreq/scaling_governor 2>/dev/null || echo 'no cpufreq')"
    echo "no_turbo: $(cat ${pstate}/no_turbo 2>/dev/null || echo unknown)"
    echo "rmem_max: $(cat /proc/sys/net/core/rmem_max)"
    echo "gcc: $(gcc --version | head -1)"
    echo "large corpus: --orders ${large_n}, sha256 $(sha256sum "${large}" | cut -d' ' -f1)"
    echo "sample: ${ITCH_SAMPLE:-none}"
    echo "rates: ${rates}; speedups: ${speedups}; runs: ${runs}; book reps: ${book_reps}"
  } > "${res}/MACHINE.txt"

  if [[ ! -f "${res}/book-throughput.json" ]]; then
    LOBWIRE_ITCH_FILE="$(pwd)/${large}" taskset -c "${book_cpu}" "${b}/lobwire_itch_book_bench" \
      --benchmark_repetitions="${book_reps}" --benchmark_enable_random_interleaving=true --benchmark_min_time=2s \
      --benchmark_out="${res}/book-throughput.json.tmp" --benchmark_out_format=json 2> "${res}/book-precheck.txt"
    mv "${res}/book-throughput.json.tmp" "${res}/book-throughput.json"
  fi

  for rate in ${rates}; do
    for r in $(seq 0 $((runs - 1))); do
      modes="fused split"
      (( r % 2 == 1 )) && modes="split fused"
      for mode in ${modes}; do
        one "${res}/rate${rate}-${mode}-run${r}.txt" "${mode}" 0 --file "${large}" --rate "${rate}"
      done
    done
  done
  clock_file="${large}"
  licensed=0
  if [[ -n "${sample}" ]]; then clock_file="${sample}"; licensed=1; fi
  for x in ${speedups}; do
    for r in $(seq 0 $((runs - 1))); do
      modes="fused split"
      (( r % 2 == 1 )) && modes="split fused"
      for mode in ${modes}; do
        one "${res}/speedup${x}-${mode}-run${r}.txt" "${mode}" "${licensed}" --file "${clock_file}" --speedup "${x}"
      done
    done
  done
  # Keep every recorded path repository-relative (no home directory).
  { grep -rl "$(pwd)/" "${res}" || true; } | xargs -r sed -i "s|$(pwd)/||g"
  echo "done: ${res}"
  ;;

*)
  echo "unknown phase ${phase}" >&2; exit 2 ;;
esac
