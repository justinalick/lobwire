#!/usr/bin/env bash
# Runs the v0.1 stress plan (ROADMAP.md, "Stress plan") and writes a log.
#
#   scripts/run-stress.sh release <build-dir>   10^9 items x 10 runs per config
#   scripts/run-stress.sh tsan    <build-dir>   10^7 items x 100 runs per config
#
# A config is (payload, delay, capacity): 2 x 2 x 5 = 20 configs. The release
# plan is long (hours on a laptop); ITEMS and RUNS override the defaults for a
# shorter pass, but only the defaults count toward the acceptance criteria.
# The log records host facts needed for the write-up and never the hostname.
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
mkdir -p results/stress
log="results/stress/$(date -u +%Y%m%dT%H%M%SZ)-${mode}-$(uname -s)-$(uname -m).log"

{
  echo "# lobwire stress ${mode}"
  echo "# date_utc: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "# os: $(uname -s) $(uname -r) $(uname -m)"
  if [[ "$(uname -s)" == Darwin ]]; then
    echo "# cpu: $(sysctl -n machdep.cpu.brand_string)"
    echo "# cachelinesize: $(sysctl -n hw.cachelinesize)"
  else
    echo "# cpu: $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ //')"
  fi
  echo "# git: $(git rev-parse HEAD)"
  echo "# compiler: $(grep -m1 CMAKE_CXX_COMPILER: "${build}/CMakeCache.txt" | cut -d= -f2)"
  echo "# build_type: $(grep -m1 CMAKE_BUILD_TYPE: "${build}/CMakeCache.txt" | cut -d= -f2)"
  echo "# items=${items} runs=${runs}"
} > "${log}"

"${bin}" --items "${items}" --runs "${runs}" --capacity all --payload all --delay all \
  2>&1 | tee -a "${log}"
echo "log: ${log}"
