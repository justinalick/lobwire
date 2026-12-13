#!/usr/bin/env bash
# Runs the v0.1 stress plan (ROADMAP.md, "Stress plan") and writes logs.
#
#   scripts/run-stress.sh release <build-dir>   10^9 items x 10 runs per config
#   scripts/run-stress.sh tsan    <build-dir>   10^7 items x 100 runs per config
#
# A config is (payload, delay, capacity): 2 x 2 x 5 = 20 configs. Each config
# runs as its own process with its own log, JOBS at a time (default: number
# of CPUs / 2, since each config uses two threads). ITEMS and RUNS override
# the defaults for a shorter pass, but only the defaults count toward the
# acceptance criteria. OUT=<dir> resumes: configs whose log ends in a SUMMARY
# line are skipped. Host facts go in HOST.txt; the hostname is never recorded.
set -euo pipefail

mode="${1:?usage: run-stress.sh release|tsan <build-dir>}"
build="${2:?usage: run-stress.sh release|tsan <build-dir>}"
case "${mode}" in
  release) items="${ITEMS:-1000000000}"; runs="${RUNS:-10}" ;;
  tsan)    items="${ITEMS:-10000000}";   runs="${RUNS:-100}" ;;
  *) echo "mode must be release or tsan" >&2; exit 2 ;;
esac

bin="${build}/stress/lobwire_stress"
[[ -x "${bin}" ]] || { echo "missing ${bin}; build first" >&2; exit 2; }
ncpu="$(getconf _NPROCESSORS_ONLN)"
jobs="${JOBS:-$(( ncpu / 2 > 0 ? ncpu / 2 : 1 ))}"
out="${OUT:-results/stress/$(date -u +%Y%m%dT%H%M%SZ)-${mode}-$(uname -s)-$(uname -m)}"
mkdir -p "${out}"

if [[ "$(uname -s)" == Darwin ]]; then
  cpu="$(sysctl -n machdep.cpu.brand_string)"
else
  cpu="$(lscpu 2>/dev/null | sed -n 's/^Model name: *//p' | head -1)"
fi
{
  echo "mode: ${mode}"
  echo "date_utc: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "os: $(uname -s) $(uname -r) $(uname -m)"
  echo "cpu: ${cpu:-unknown}"
  echo "cpus_online: ${ncpu}, parallel_configs: ${jobs}"
  echo "git: $(git rev-parse HEAD)"
  echo "compiler: $(grep -m1 CMAKE_CXX_COMPILER: "${build}/CMakeCache.txt" | cut -d= -f2)"
  echo "build_type: $(grep -m1 CMAKE_BUILD_TYPE: "${build}/CMakeCache.txt" | cut -d= -f2)"
  echo "items=${items} runs=${runs}"
} > "${out}/HOST.$(date -u +%s).txt"

run_config() {
  local payload="$1" delay="$2" cap="$3"
  local log="${out}/${payload}-${delay}-cap${cap}.log"
  if [[ -f "${log}" ]] && grep -q '^SUMMARY' "${log}"; then
    echo "skip ${payload} ${delay} cap=${cap} (complete)"
    return 0
  fi
  # Keep the evidence of an earlier crash (for example a TSan report) instead
  # of overwriting it on resume.
  [[ -f "${log}" ]] && mv "${log}" "${log}.crashed.$(date -u +%s)"
  "${bin}" --items "${items}" --runs "${runs}" --capacity "${cap}" --payload "${payload}" \
    --delay "${delay}" > "${log}.tmp" 2>&1 || true
  mv "${log}.tmp" "${log}"
  echo "done ${payload} ${delay} cap=${cap}: $(grep '^SUMMARY' "${log}" || echo 'NO SUMMARY (crashed?)')"
}

for payload in narrow wide; do
  for delay in none random; do
    for cap in 1 2 64 1024 65536; do
      while (( $(jobs -rp | wc -l) >= jobs )); do sleep 1; done
      run_config "${payload}" "${delay}" "${cap}" &
    done
  done
done
wait

echo "== totals (${out}) =="
passes=0; failures=0; incomplete=0
for log in "${out}"/*.log; do
  if s="$(grep '^SUMMARY' "${log}")"; then
    passes=$(( passes + $(sed 's/.*passes=\([0-9]*\).*/\1/' <<<"${s}") ))
    failures=$(( failures + $(sed 's/.*failures=\([0-9]*\).*/\1/' <<<"${s}") ))
  else
    incomplete=$(( incomplete + 1 )); echo "incomplete: ${log}"
  fi
done
echo "passes=${passes} failures=${failures} incomplete_configs=${incomplete}" | tee "${out}/TOTALS.txt"
[[ ${failures} -eq 0 && ${incomplete} -eq 0 ]]
