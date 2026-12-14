#!/usr/bin/env bash
# Runs the v0.1 latency matrix: every queue, RUNS independent processes each,
# closed and open loop. Writes one directory per invocation under results/.
#
#   scripts/run-latency.sh <build-dir> <cpuA,cpuB> <machine-id> [extra harness args]
#
#   OUT=<dir> resumes an earlier invocation: runs whose output is complete
#   are skipped, so an interrupted host (for example a reclaimed spot
#   instance) costs only the runs that had not finished.
#
#   RUNS (default 10), SAMPLES (default 10000000), RATE (open-loop msgs/s,
#   default 1000000), PAYLOAD (default 64), CAPACITY (default 1024),
#   MODES (default "closed open"), QUEUES (default
#   "lobwire64 lobwire128 rigtorp boost"), OPEN_T1 (default "callback"; set
#   "callback after-pop" to interleave both open-loop timing points, see
#   --open-t1 in the harness; after-pop runs are named open-<queue>-t1after).
#
# <machine-id> is the ID from docs/HARDWARE.md. The hostname is never
# recorded. Any run the harness marks NOT PUBLISHABLE makes the whole
# directory unpublishable; the script says so at the end.
set -euo pipefail

build="${1:?usage: run-latency.sh <build-dir> <cpuA,cpuB> <machine-id> [args]}"
cpus="${2:?missing cpu pair}"
machine="${3:?missing machine id from docs/HARDWARE.md}"
shift 3
runs="${RUNS:-10}"
samples="${SAMPLES:-10000000}"
rate="${RATE:-1000000}"
payload="${PAYLOAD:-64}"
capacity="${CAPACITY:-1024}"
modes="${MODES:-closed open}"

bin="${build}/bench/lobwire_latency"
[[ -x "${bin}" ]] || { echo "missing ${bin}; build first" >&2; exit 2; }

out="${OUT:-results/latency/$(date -u +%Y%m%dT%H%M%SZ)-${machine}-p${payload}-c${capacity}}"
mkdir -p "${out}"

[[ -f "${out}/MACHINE.txt" ]] && mv "${out}/MACHINE.txt" "${out}/MACHINE.$(date -u +%s).txt"
{
  echo "machine_id: ${machine}"
  echo "date_utc: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "git: $(git rev-parse HEAD)$(git diff --quiet || echo ' (dirty)')"
  echo "command: $0 ${build} ${cpus} ${machine} $*"
  echo "env: RUNS=${runs} SAMPLES=${samples} RATE=${rate} PAYLOAD=${payload} CAPACITY=${capacity} MODES=${modes} OPEN_T1=${OPEN_T1:-callback}"
  echo "kernel_cmdline: $(cat /proc/cmdline 2>/dev/null || echo unknown)"
  for c in ${cpus//,/ }; do
    gov="/sys/devices/system/cpu/cpu${c}/cpufreq/scaling_governor"
    echo "cpu${c}_governor: $(cat "${gov}" 2>/dev/null || echo unknown)"
    echo "cpu${c}_thread_siblings: $(cat /sys/devices/system/cpu/cpu${c}/topology/thread_siblings_list 2>/dev/null || echo unknown)"
  done
  echo "no_turbo: $(cat /sys/devices/system/cpu/intel_pstate/no_turbo 2>/dev/null || echo unknown)"
  echo "microcode: $(grep -m1 microcode /proc/cpuinfo 2>/dev/null | cut -d: -f2- | tr -d ' ' || echo unknown)"
} > "${out}/MACHINE.txt"

publishable=yes
# Run index is the outer loop so every queue and mode is sampled across the
# whole session: a slow drift in machine state (thermal, frequency, memory
# placement) then spreads over all queues instead of looking like a queue
# difference. The first bare-metal run used queue-outer order; see
# docs/v0.1-results.md, Limitations.
for ((r = 0; r < runs; r++)); do
  for mode in ${modes}; do
    t1s=callback
    [[ "${mode}" == open ]] && t1s="${OPEN_T1:-callback}"
    for t1 in ${t1s}; do
    for q in ${QUEUES:-lobwire64 lobwire128 rigtorp boost}; do
      base="${out}/${mode}-${q}-run${r}"
      [[ "${t1}" == after-pop ]] && base="${out}/${mode}-${q}-t1after-run${r}"
      args=(--queue "${q}" --capacity "${capacity}" --payload "${payload}" --mode "${mode}"
            --samples "${samples}" --cpus "${cpus}" --run-index "${r}"
            --hdr-log "${base}.hlog" --percentiles "${base}.hgrm")
      [[ "${mode}" == open ]] && args+=(--rate "${rate}" --open-t1 "${t1}")
      # A run is complete only if its summary printed the max line; partial
      # files from an interrupted run are overwritten.
      if [[ -f "${base}.txt" ]] && grep -q '^max ' "${base}.txt"; then
        echo "${mode} ${q} run ${r}: already complete, skipped"
        grep -q 'publishable: yes' "${base}.txt" || publishable=no
        continue
      fi
      "${bin}" "${args[@]}" "$@" > "${base}.txt.tmp"
      mv "${base}.txt.tmp" "${base}.txt"
      grep -q 'publishable: yes' "${base}.txt" || publishable=no
      echo "${mode} ${q} t1=${t1} run ${r}: $(grep -E '^p99 ' "${base}.txt" | awk '{print "p99=" $2 "ns"}')"
    done
    done
  done
done

echo "results: ${out}"
if [[ "${publishable}" != yes ]]; then
  echo "NOT PUBLISHABLE: at least one run was not publishable; see *.txt. Do not commit." >&2
  exit 1
fi
