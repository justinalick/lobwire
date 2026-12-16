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
#      synthetic corpus, BOOK_REPS repetitions, random interleaving. The
#      corpus is generated with --max-live MAX_LIVE (default 4000 live
#      orders per locate) so book depth levels off; without the cap the
#      generator's book grows for the whole file and the cost per message
#      grows with it (2026-12-16: 171 to 1,979 ns/message in the container).
#   2. Optional sample-file book check (ITCH_SAMPLE, as in itch-bench-box.sh):
#      PASS or FAIL plus a mean ns/message timing line (a rate, no counts)
#      is written to results/.
#   3. Rate sweep: for each rate in RATES (datagrams/s) at or under
#      CAPACITY_FRACTION (default 0.8) of the book capacity measured in step
#      1, RUNS rounds, each round running fused and split back to back in
#      alternating order (interleaved A/B in one session). Rates over it are
#      listed as skipped in CAPACITY.txt, and the sweep stops at the first
#      rate where both modes lose datagrams in round 0 (RATES must ascend).
#      One pipeline process per run, fed by lobwire_itch_udp_send over
#      loopback. A run that loses a datagram ends
#      and is recorded as failed: its percentiles are kept for diagnosis but
#      never published as latency.
#   4. File-clock replay: the same at SPEEDUPS (default 10; the file's own
#      ITCH timestamps divided by each factor), REPLAY_RUNS rounds (default
#      3), on the sample file if given, else on the synthetic corpus (whose
#      timestamps are generated, not real).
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
speedups="${SPEEDUPS:-10}"
replay_runs="${REPLAY_RUNS:-3}"
book_reps="${BOOK_REPS:-10}"
send_cpu="${SEND_CPU:-2}"
rx_cpu="${RX_CPU:-4}"
book_cpu="${BOOK_CPU:-6}"
rcvbuf="${RCVBUF:-8388608}"
large_n="${LARGE_ORDERS:-5000000}"
max_live="${MAX_LIVE:-4000}"
large="build-itch-corpus-${large_n}-live${max_live}.bin"
capacity_fraction="${CAPACITY_FRACTION:-0.8}"
sample_bytes="${SAMPLE_BYTES:-1073741824}"
b="build-pipeline/bench"
if [[ "${QUICK:-0}" == 1 ]]; then runs=1; replay_runs=1; rates="${rates%% *}"; speedups="${speedups%% *}"; book_reps=1; fi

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
  local clock="${large}" clock_secs=0 x t clock_dg="${dg}"
  if [[ -n "${ITCH_SAMPLE:-}" ]]; then
    clock="data/itch/${ITCH_SAMPLE%.gz}.head"
    # Before the sample is fetched: at most one datagram per 1,400 bytes of
    # file, each at most 1 ms apart (the gap cap). On 01302020's 1 GiB prefix
    # the true figures were 613 s at 1x and 293 s at 10x (2026-12-16).
    clock_dg=$(( sample_bytes / 1400 ))
  fi
  for x in ${speedups}; do
    if [[ -x "${b}/lobwire_itch_udp_send" && -f "${clock}" ]]; then
      t="$("${b}/lobwire_itch_udp_send" --file "${clock}" --speedup "${x}" --pack-only | sed -n 's/.*timetable_s \([0-9.]*\).*/\1/p')"
    else
      t="$(awk -v d="${clock_dg}" 'BEGIN { printf "%.0f", d / 1000 }')"  # the 1 ms gap cap bound
    fi
    clock_secs="$(awk -v a="${clock_secs}" -v t="${t}" 'BEGIN { printf "%.1f", a + t + 1.5 }')"
  done
  local secs
  secs="$(awk -v dg="${dg}" -v rates="${rates}" -v runs="${runs}" -v cs="${clock_secs}" -v rr="${replay_runs}" -v br="${book_reps}" 'BEGIN {
    n = split(rates, r, " "); s = 0
    for (i = 1; i <= n; i++) s += (dg / r[i] + 1.5) * 2 * runs
    s += cs * 2 * rr
    s += br * 12 + 90
    printf "%d", s }')"
  echo "estimate: RATES='${rates}' RUNS=${runs} SPEEDUPS='${speedups}' corpus ${large_n} orders (${dg} datagrams)"
  echo "  ${nr} rates x 2 modes x ${runs} rounds; ${ns} file-clock speedups x 2 modes x ${replay_runs} rounds on ${clock} (${clock_secs} s per round, upper bound until the file exists)"
  echo "  about $(( secs / 60 )) min after the build (an upper bound: rates over book capacity are skipped)"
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
    --max-live "${max_live}" --binaryfile "${large}" --no-text > /dev/null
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
      --head-bytes "${sample_bytes}"
    if "${b}/lobwire_itch_book_check" "${sample}" > data/itch/book-check.log 2>&1; then
      {
        echo "PASS: lobwire's Book and itchcpp's BookManager agree on every chunk's best levels and the final book for the first ${sample_bytes} bytes of ${ITCH_SAMPLE}"
        grep '^timing:' data/itch/book-check.log || true  # a rate, no counts
      } > "${res}/SAMPLE-BOOK-CHECK.txt"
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
    echo "large corpus: --orders ${large_n} --max-live ${max_live}, sha256 $(sha256sum "${large}" | cut -d' ' -f1)"
    echo "sample: ${ITCH_SAMPLE:-none}"
    echo "rates: ${rates}; speedups: ${speedups}; runs: ${runs}; replay runs: ${replay_runs}; book reps: ${book_reps}; capacity fraction: ${capacity_fraction}"
  } > "${res}/MACHINE.txt"

  if [[ ! -f "${res}/book-throughput.json" ]]; then
    LOBWIRE_ITCH_FILE="$(pwd)/${large}" taskset -c "${book_cpu}" "${b}/lobwire_itch_book_bench" \
      --benchmark_repetitions="${book_reps}" --benchmark_enable_random_interleaving=true --benchmark_min_time=2s \
      --benchmark_out="${res}/book-throughput.json.tmp" --benchmark_out_format=json 2> "${res}/book-precheck.txt"
    mv "${res}/book-throughput.json.tmp" "${res}/book-throughput.json"
  fi

  # Book capacity in datagrams/s: the book benchmark's median lobwire
  # file-to-book rate over the corpus's messages per datagram. A rate above
  # CAPACITY_FRACTION of it overloads the consumer, so the socket buffer
  # fills and the run ends at the first lost datagram (2026-12-16 partial
  # run): such rates are recorded as skipped, not run.
  msgs_per_dg="$("${b}/lobwire_itch_udp_send" --file "${large}" --pack-only | awk '{ printf "%.3f", $4 / $2 }')"
  book_mps="$(python3 -I -c 'import json, statistics, sys
d = json.load(open(sys.argv[1]))
v = [x["items_per_second"] for x in d["benchmarks"]
     if x["run_name"] == "BM_LobwireFile/prebuilt" and x["run_type"] == "iteration"]
print("%.0f" % statistics.median(v))' \
    "${res}/book-throughput.json")"
  cap_dg="$(awk -v m="${book_mps}" -v k="${msgs_per_dg}" 'BEGIN { printf "%d", m / k }')"
  echo "book capacity: ${book_mps} messages/s, ${msgs_per_dg} messages/datagram, ${cap_dg} datagrams/s; running rates up to ${capacity_fraction} of it" \
    > "${res}/CAPACITY.txt"
  for rate in ${rates}; do
    if awk -v r="${rate}" -v c="${cap_dg}" -v f="${capacity_fraction}" 'BEGIN { exit !(r > c * f) }'; then
      echo "skipped rate ${rate}: over ${capacity_fraction} of book capacity (${cap_dg} datagrams/s)" >> "${res}/CAPACITY.txt"
      continue
    fi
    over=0
    for r in $(seq 0 $((runs - 1))); do
      modes="fused split"
      (( r % 2 == 1 )) && modes="split fused"
      for mode in ${modes}; do
        one "${res}/rate${rate}-${mode}-run${r}.txt" "${mode}" 0 --file "${large}" --rate "${rate}"
      done
      # The book benchmark leaves out receive, parse and per-message stamping,
      # so it overstates what the pipeline sustains. If both modes lose
      # datagrams in the first round, this rate and every higher one (RATES
      # ascend) are over capacity: stop instead of paying for more losses.
      if (( r == 0 )) && grep -q '^FAIL at datagram' "${res}/rate${rate}-fused-run0.txt" \
          && grep -q '^FAIL at datagram' "${res}/rate${rate}-split-run0.txt"; then
        echo "stopped at rate ${rate}: both modes lost datagrams in round 0; higher rates not run" >> "${res}/CAPACITY.txt"
        over=1
        break
      fi
    done
    (( over == 1 )) && break
  done
  clock_file="${large}"
  licensed=0
  if [[ -n "${sample}" ]]; then clock_file="${sample}"; licensed=1; fi
  for x in ${speedups}; do
    for r in $(seq 0 $((replay_runs - 1))); do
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
