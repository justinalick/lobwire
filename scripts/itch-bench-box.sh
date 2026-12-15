#!/usr/bin/env bash
# Runs the v0.4 ITCH 5.0 parser measurements on a dedicated (bare-metal)
# Linux host. Run from a clone of this repository on the host itself:
#
#   scripts/bench-box.sh deps                 toolchain (shared with v0.1)
#   scripts/itch-bench-box.sh deps            adds a Java runtime: configuring
#                                             the tree runs sbe-tool for the
#                                             v0.3 baseline, even for ITCH-only
#                                             targets
#   scripts/itch-bench-box.sh build           GCC Release builds, portable and
#                                             -march=native, plus the tests
#   scripts/itch-bench-box.sh estimate        print the expected wall time (and
#                                             cost, if PRICE_PER_HOUR is set)
#   scripts/itch-bench-box.sh run <machine-id>   prints the same estimate first
#   scripts/itch-bench-box.sh perf <machine-id>  hardware counters for the
#                                             x86 loss (portable build only)
#
# PROFILE (default lean) sets how much is measured:
#   lean  per-type rows (23 types x 2 parsers) on the fixtures only, 10
#         repetitions; on the large and sample corpora only the five
#         whole-corpus rows (*/all). Per-type rows moved little between the
#         fixtures and the large corpus in the 2026-12-15 run (median 0.2% on
#         c7i, 4.6% on c8g; one row 32%), so they are measured on the fixtures
#         only. About 13 minutes per build kind.
#   full  every row on every corpus, 20 repetitions on the fixtures and 10 on
#         the others. About 70 minutes per build kind: the 2026-12-15 run was
#         stopped part way because of this.
# KINDS (default "portable native") picks the builds to measure, for example
# KINDS=native. A result file that already exists is skipped, so a stopped run
# resumes where it left off.
#
# Corpora:
#   - fixtures: the committed 1,583 synthetic messages (fits in L1/L2).
#   - large: LARGE_ORDERS (default 5*10^6) synthetic order events from the
#     committed generator, about 5 million messages and 170 MB, larger than
#     any last-level cache on the measured machines. Written to a git-ignored
#     build directory.
#   - sample (optional): ITCH_SAMPLE=<file name from emi.nasdaq.com>, the
#     first SAMPLE_BYTES (default 1 GiB) of a Nasdaq sample file, fetched by
#     scripts/fetch-itch-sample.sh into data/itch/ (git-ignored). First
#     lobwire_itch_check must agree field by field with itchcpp on every
#     message; only PASS or FAIL and the file name are written to results/,
#     never message content or counts (ROADMAP v0.4: publish timing only).
#
# Interleaving: throughput runs lobwire and itchcpp in one Google Benchmark
# process with --benchmark_enable_random_interleaving, so the baseline is
# rerun in the same session, in random order, every repetition. Latency
# alternates which parser goes first per pass, over RUNS processes.
#
# ITCH_LATENCY_EXTRA passes extra flags to lobwire_itch_latency (for example
# --dev when testing this script on a VM; such output is never published).
#
# QUICK=1 cuts throughput repetitions to one short run, to test the script.
#
# Measured core: MEASURE_CPU (default 2). On Intel the frequency is fixed
# (turbo off, P-state pinned) unless FIXED_FREQ=0, as in v0.1 to v0.3.
# Results go to results/<machine-id>/. Nothing here records the hostname,
# addresses, or cloud account details.
set -euo pipefail

phase="${1:?usage: itch-bench-box.sh deps|build|estimate|run|perf <machine-id>}"
cpu="${MEASURE_CPU:-2}"
runs="${RUNS:-10}"
profile="${PROFILE:-lean}"
kinds="${KINDS:-portable native}"
large_n="${LARGE_ORDERS:-5000000}"
large="build-itch-corpus-${large_n}.bin"

case "${profile}" in
lean) fix_reps=10 big_filter='/all$' ;;
full) fix_reps=20 big_filter='.' ;;
*) echo "PROFILE must be lean or full" >&2; exit 2 ;;
esac

# Wall-time estimate. Google Benchmark spends about 1.5x --benchmark_min_time
# per repetition (warm-up and iteration-count search): 1.36x on the fixtures
# in the 2026-12-15 run, 1.5x on the large corpus in a container. Latency is
# about 10 s per run (load the large corpus, 5 passes of 10^6 messages per
# parser). Setup after the build: corpus generation about 70 s; the sample
# fetch and check, assumed 5 minutes (network bound).
estimate() {
  local b="build-itch-portable/bench/lobwire_itch_bench"
  local n_all=53 n_big=5  # row counts when this was written; recounted if built
  [[ "${big_filter}" == . ]] && n_big="${n_all}"
  if [[ -x "${b}" ]]; then
    n_all="$("${b}" --benchmark_list_tests | wc -l)"
    n_big="$("${b}" --benchmark_list_tests | grep -c "${big_filter}" || true)"
  fi
  local corpora=1 setup=70
  if [[ -n "${ITCH_SAMPLE:-}" ]]; then corpora=2; setup=370; fi
  # fixtures: rows x reps x 0.75 s; large and sample: rows x 10 x 3 s; latency
  local per_kind=$(( n_all * fix_reps * 3 / 4 + corpora * n_big * 30 + runs * 10 ))
  local nk; nk="$(wc -w <<< "${kinds}")"
  local secs=$(( setup + nk * per_kind ))
  echo "estimate: PROFILE=${profile} KINDS='${kinds}' sample=${ITCH_SAMPLE:-none}"
  echo "  ${n_all} rows x ${fix_reps} reps on fixtures; ${n_big} rows x 10 reps on large${ITCH_SAMPLE:+ and sample}; ${runs} latency runs"
  echo "  about $(( per_kind / 60 )) min per build kind, $(( secs / 60 )) min in all after the build"
  if [[ -n "${PRICE_PER_HOUR:-}" ]]; then
    awk -v s="${secs}" -v p="${PRICE_PER_HOUR}" \
      'BEGIN { printf "  about $%.2f for this box at $%s/hour, plus boot and build time\n", s / 3600 * p, p }'
  else
    echo "  set PRICE_PER_HOUR (this box's spot price) to print a cost"
  fi
}

case "${phase}" in
estimate)
  estimate
  ;;

deps)
  command -v java >/dev/null || sudo apt-get install -y openjdk-17-jre-headless
  java -version
  ;;

build)
  command -v java >/dev/null || {
    echo "no java: run scripts/itch-bench-box.sh deps first (CMake needs Java 17+)" >&2
    exit 1
  }
  for kind in portable native; do
    native=OFF
    [[ "${kind}" == native ]] && native=ON
    CC=gcc CXX=g++ cmake -S . -B "build-itch-${kind}" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DLOBWIRE_NATIVE="${native}"
    cmake --build "build-itch-${kind}" --target lobwire_itch_bench lobwire_itch_latency \
      lobwire_itch_check lobwire_itch_tests lobwire_itch_differential_tests
    "build-itch-${kind}/tests/lobwire_itch_tests"
    "build-itch-${kind}/tests/lobwire_itch_differential_tests"
  done
  ;;

run)
  machine="${2:?usage: itch-bench-box.sh run <machine-id>}"
  res="results/${machine}"
  mkdir -p "${res}"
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

  [[ -f "${large}" ]] || python3 -I scripts/gen-itch-fixtures.py --orders "${large_n}" \
    --binaryfile "${large}" --no-text > /dev/null

  sample=""
  if [[ -n "${ITCH_SAMPLE:-}" ]]; then
    sample="data/itch/${ITCH_SAMPLE%.gz}.head"
    [[ -f "${sample}" ]] || scripts/fetch-itch-sample.sh "${ITCH_SAMPLE}" \
      --head-bytes "${SAMPLE_BYTES:-1073741824}"
    if build-itch-portable/bench/lobwire_itch_check "${sample}" > data/itch/check.log 2>&1; then
      echo "PASS: lobwire and itchcpp agree field by field on every complete message in the first ${SAMPLE_BYTES:-1073741824} bytes of ${ITCH_SAMPLE}" > "${res}/SAMPLE-CHECK.txt"
    else
      echo "FAIL: see data/itch/check.log on the box (not published)" > "${res}/SAMPLE-CHECK.txt"
      sample=""
    fi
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
    echo "messages.hex sha256: $(sha256sum fixtures/itch/messages.hex | cut -d' ' -f1)"
    echo "large corpus: --orders ${large_n}, sha256 $(sha256sum "${large}" | cut -d' ' -f1)"
    echo "sample: ${ITCH_SAMPLE:-none} ${ITCH_SAMPLE:+(first ${SAMPLE_BYTES:-1073741824} decompressed bytes)}"
    echo "runs: ${runs}"
    echo "profile: ${profile} kinds: ${kinds}"
  } > "${res}/MACHINE.txt"

  for kind in ${kinds}; do
    b="build-itch-${kind}/bench"
    out="${res}/${kind}"
    mkdir -p "${out}"
    tput() {  # name, corpus path or empty, repetitions, min time, filter
      [[ -f "${out}/throughput-$1.json" ]] && return 0
      LOBWIRE_ITCH_FILE="$2" taskset -c "${cpu}" "${b}/lobwire_itch_bench" \
        --benchmark_filter="${5:-.}" --benchmark_repetitions="$3" --benchmark_enable_random_interleaving=true --benchmark_min_time="$4" \
        --benchmark_out="${out}/throughput-$1.json.tmp" --benchmark_out_format=json
      mv "${out}/throughput-$1.json.tmp" "${out}/throughput-$1.json"
    }
    if [[ "${QUICK:-0}" == 1 ]]; then  # script test only; never published
      tput fixtures "" 1 0.01s
      tput large "$(pwd)/${large}" 1 0.01s
      if [[ -n "${sample}" ]]; then tput sample "$(pwd)/${sample}" 1 0.01s; fi
    else
      tput fixtures "" "${fix_reps}" 0.5s
      tput large "$(pwd)/${large}" 10 2s "${big_filter}"
      if [[ -n "${sample}" ]]; then tput sample "$(pwd)/${sample}" 10 2s "${big_filter}"; fi
    fi
    for r in $(seq 0 $((runs - 1))); do
      [[ -f "${out}/latency-run${r}.txt" ]] && continue
      mkdir -p "${out}/hgrm-run${r}"
      LOBWIRE_ITCH_FILE="$(pwd)/${large}" "${b}/lobwire_itch_latency" ${ITCH_LATENCY_EXTRA:-} \
        --cpu "${cpu}" --passes 5 --max-messages 1000000 \
        --out "${out}/hgrm-run${r}" > "${out}/latency-run${r}.txt.tmp"
      mv "${out}/latency-run${r}.txt.tmp" "${out}/latency-run${r}.txt"
    done
  done
  # Keep every recorded path repository-relative (no home directory).
  { grep -rl "$(pwd)/" "${res}" || true; } | xargs -r sed -i "s|$(pwd)/||g"
  echo "done: ${res}"
  ;;

perf)
  # Hardware counters behind the 2026-12-15 x86 loss (docs/v0.4-results.md,
  # Findings 1 and 2). Portable build only, the build that lost. One
  # benchmark row per process under `perf stat --all-user`, with a fixed
  # iteration count so every counted replay is a reported one (no Google
  # Benchmark calibration). Corpus load is counted too; a setup-only process
  # per corpus and round is subtracted by scripts/itch-perf-summary.py.
  # Parsers alternate which goes first by round (interleaved A/B in one
  # session). Rows:
  #   large corpus  All, Book (lobwire, itchcpp eager, overlay), All/A
  #   fixtures      Book (lobwire, overlay): does the 1,583-message sequence
  #                 get learned by the branch predictor?
  # Events: cycles, instructions, branches, branch misses, L1d and LLC load
  # misses, dTLB load misses, and on Intel ld_blocks.store_forward (loads
  # blocked by a failed store-to-load forward); plus top-down level 1.
  machine="${2:?usage: itch-bench-box.sh perf <machine-id>}"
  rounds="${PERF_ROUNDS:-3}"
  res="results/${machine}/perf"
  mkdir -p "${res}"
  command -v perf >/dev/null || sudo apt-get install -y "linux-tools-$(uname -r)" linux-tools-common
  perf --version
  echo -1 | sudo tee /proc/sys/kernel/perf_event_paranoid >/dev/null || true
  echo 0 | sudo tee /proc/sys/kernel/nmi_watchdog >/dev/null || true  # frees a counter
  pstate=/sys/devices/system/cpu/intel_pstate
  if [[ "${FIXED_FREQ:-1}" == 1 && -d "${pstate}" ]]; then
    echo 1 | sudo tee "${pstate}/no_turbo" >/dev/null
    echo 100 | sudo tee "${pstate}/max_perf_pct" >/dev/null
    echo 100 | sudo tee "${pstate}/min_perf_pct" >/dev/null
  fi
  [[ -f "${large}" ]] || python3 -I scripts/gen-itch-fixtures.py --orders "${large_n}" \
    --binaryfile "${large}" --no-text > /dev/null
  b="build-itch-portable/bench/lobwire_itch_bench"
  # 7 + 2 rows, 2 processes each (counters, top-down), about 8 s per process,
  # plus setup processes: about 2.6 min per round.
  echo "estimate: ${rounds} rounds, about $(( rounds * 160 / 60 + 2 )) min after the build"
  {
    echo "machine_id: ${machine}"
    echo "perf: $(perf --version)"
    echo "cpu: $(lscpu | sed -n 's/^Model name: *//p')"
    echo "measured_cpu: ${cpu}"
    echo "no_turbo: $(cat ${pstate}/no_turbo 2>/dev/null || echo unknown)"
    echo "gcc: $(gcc --version | head -1)"
    echo "build: portable"
    echo "rounds: ${rounds}"
    echo "messages.hex sha256: $(sha256sum fixtures/itch/messages.hex | cut -d' ' -f1)"
    echo "large corpus: --orders ${large_n}, sha256 $(sha256sum "${large}" | cut -d' ' -f1)"
  } > "${res}/PERF.txt"

  events="cycles,instructions,branches,branch-misses,L1-dcache-load-misses,LLC-load-misses,dTLB-load-misses"
  perf list 2>/dev/null | grep -q 'ld_blocks.store_forward' && events="${events},ld_blocks.store_forward"
  count() {  # <out-prefix> <corpus path or empty> <filter> <iterations>
    local out="$1" corpus="$2" filter="$3" n="$4"
    [[ -f "${out}-basic.csv" ]] || LOBWIRE_ITCH_FILE="${corpus}" perf stat -x, --all-user -e "${events}" \
      -o "${out}-basic.csv" -- taskset -c "${cpu}" "${b}" --benchmark_filter="${filter}" \
      --benchmark_min_time="${n}x" --benchmark_out="${out}-bench.json" --benchmark_out_format=json \
      >/dev/null 2>"${out}.log" || true
    [[ -f "${out}-topdown.csv" ]] || LOBWIRE_ITCH_FILE="${corpus}" perf stat -x, --all-user -M TopdownL1 \
      -o "${out}-topdown.csv" -- taskset -c "${cpu}" "${b}" --benchmark_filter="${filter}" \
      --benchmark_min_time="${n}x" >/dev/null 2>>"${out}.log" || true
  }
  L="$(pwd)/${large}"
  for r in $(seq 0 $((rounds - 1))); do
    count "${res}/setup-large-r${r}" "${L}" '^none$' 1
    count "${res}/setup-fixtures-r${r}" "" '^none$' 1
    # name:filter:iterations, about 8 s each on a 2.4 GHz Sapphire Rapids core
    rows=(
      "large-lobwire-all:^BM_LobwireAll/all\$:80"
      "large-itchcpp-all:^BM_ItchcppAll/all\$:90"
      "large-lobwire-allA:^BM_LobwireAll/A\$:170"
      "large-itchcpp-allA:^BM_ItchcppAll/A\$:300"
      "large-lobwire-book:^BM_LobwireBook/all\$:90"
      "large-overlay-book:^BM_OverlayBook/all\$:110"
      "large-itchcpp-book:^BM_ItchcppBook/all\$:90"
      "fixtures-lobwire-book:^BM_LobwireBook/all\$:1000000"
      "fixtures-overlay-book:^BM_OverlayBook/all\$:550000"
    )
    (( r % 2 == 1 )) && rows=($(printf '%s\n' "${rows[@]}" | tac))
    for row in "${rows[@]}"; do
      IFS=: read -r name filter n <<< "${row}"
      corpus=""
      [[ "${name}" == large-* ]] && corpus="${L}"
      count "${res}/${name}-r${r}" "${corpus}" "${filter}" "${n}"
    done
  done
  { grep -rl "$(pwd)/" "${res}" || true; } | xargs -r sed -i "s|$(pwd)/||g"
  echo "done: ${res} (summarize with scripts/itch-perf-summary.py ${res})"
  ;;

*)
  echo "unknown phase ${phase}" >&2; exit 2 ;;
esac
