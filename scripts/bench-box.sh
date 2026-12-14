#!/usr/bin/env bash
# Runs the v0.1 hardware plan on a dedicated (bare-metal) Linux host.
# Run from a clone of this repository on the host itself, in phases:
#
#   scripts/bench-box.sh deps        install toolchain and libraries (Ubuntu)
#   scripts/bench-box.sh isolate     add isolcpus/nohz_full/rcu_nocbs for the
#                                    measured cores, then reboot by hand
#   scripts/bench-box.sh build       Release (GCC) and TSan (Clang) builds
#   scripts/bench-box.sh run <machine-id>
#                                    hiccup, throughput, latency, stress
#                                    (Release, TSan); resumable. STEPS picks
#                                    a subset, e.g. STEPS="hiccup throughput
#                                    latency ratesweep". On Intel the
#                                    frequency is fixed (turbo off) unless
#                                    FIXED_FREQ=0.
#
# Measured cores: MEASURE_CPUS (default "2,4"), two physical cores that are
# not SMT siblings. They and their SMT siblings are isolated; stress runs
# use the remaining cores. Results go to results/<machine-id>/. Nothing here
# records the hostname, addresses, or cloud account details.
set -euo pipefail

phase="${1:?usage: bench-box.sh deps|isolate|build|run <machine-id>}"
measure="${MEASURE_CPUS:-2,4}"
a="${measure%,*}"; b="${measure#*,}"

siblings() {  # cpu -> its SMT sibling list, e.g. "2,50"
  cat "/sys/devices/system/cpu/cpu$1/topology/thread_siblings_list"
}

case "${phase}" in
deps)
  sudo apt-get update
  sudo apt-get install -y build-essential cmake ninja-build clang libclang-rt-dev \
    libboost-dev zlib1g-dev git util-linux
  ;;

isolate)
  iso="$(siblings "${a}"),$(siblings "${b}")"
  echo "isolating ${iso}"
  echo "GRUB_CMDLINE_LINUX_DEFAULT=\"\$GRUB_CMDLINE_LINUX_DEFAULT isolcpus=${iso} nohz_full=${iso} rcu_nocbs=${iso}\"" |
    sudo tee /etc/default/grub.d/99-lobwire.cfg
  sudo update-grub
  echo "Reboot now, then check /proc/cmdline."
  ;;

build)
  CC=gcc CXX=g++ cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build build-release
  ctest --test-dir build-release --output-on-failure
  CC=clang CXX=clang++ cmake -S . -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DLOBWIRE_TSAN=ON -DLOBWIRE_BUILD_BENCH=OFF
  cmake --build build-tsan
  ;;

run)
  machine="${2:?usage: bench-box.sh run <machine-id>}"
  res="results/${machine}"
  steps=" ${STEPS:-hiccup throughput latency stress} "
  mkdir -p "${res}"

  # Fixed frequency on Intel: turbo off and the P-state pinned at its
  # non-turbo maximum, so run-to-run spread is not frequency drift. Skipped
  # where intel_pstate is absent (for example Graviton, which exposes no
  # cpufreq at all). FIXED_FREQ=0 leaves the platform default.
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
    echo "measured_cpus: ${measure} siblings: $(siblings "${a}") / $(siblings "${b}")"
    for c in "${a}" "${b}"; do
      echo "cpu${c} L2 shared_with: $(cat /sys/devices/system/cpu/cpu${c}/cache/index2/shared_cpu_list 2>/dev/null || echo unknown)"
      echo "cpu${c} L3 shared_with: $(cat /sys/devices/system/cpu/cpu${c}/cache/index3/shared_cpu_list 2>/dev/null || echo unknown)"
    done
    echo "governor: $(cat /sys/devices/system/cpu/cpu${a}/cpufreq/scaling_governor 2>/dev/null || echo 'no cpufreq')"
    echo "no_turbo: $(cat /sys/devices/system/cpu/intel_pstate/no_turbo 2>/dev/null || echo unknown)"
    echo "perf_pct_min_max: $(cat ${pstate}/min_perf_pct 2>/dev/null || echo unknown) $(cat ${pstate}/max_perf_pct 2>/dev/null || echo unknown)"
    echo "cpu${a}_cur_khz: $(cat /sys/devices/system/cpu/cpu${a}/cpufreq/scaling_cur_freq 2>/dev/null || echo unknown)"
    echo "gcc: $(gcc --version | head -1)"
    echo "clang: $(clang --version | head -1)"
  } > "${res}/MACHINE.txt"

  # 1. Hiccup: measured cores and one ordinary core, 20 s each.
  if [[ "${steps}" == *" hiccup "* && ! -f "${res}/hiccup.txt" ]]; then
    for c in "${a}" "${b}" 0; do build-release/bench/lobwire_hiccup --cpu "${c}" --seconds 20; done \
      > "${res}/hiccup.txt.tmp" && mv "${res}/hiccup.txt.tmp" "${res}/hiccup.txt"
  fi
  cat "${res}/hiccup.txt" 2>/dev/null || true

  # 2. Throughput, measured pair, 10 repetitions (includes pad 64 vs 128).
  #    Per-repetition rows are kept, not only aggregates, so a timing
  #    artifact (like the whole-millisecond one in the first run) is visible.
  #    Repetitions are randomly interleaved across queues so that frequency or
  #    thermal drift lands on every queue alike instead of on whichever queue
  #    ran last (project rule: baselines interleaved in the same session).
  if [[ "${steps}" == *" throughput "* && ! -f "${res}/throughput.json" ]]; then
    LOBWIRE_BENCH_CPUS="${measure}" build-release/bench/lobwire_throughput_bench \
      --benchmark_repetitions=10 --benchmark_enable_random_interleaving=true \
      --benchmark_out="${res}/throughput.json.tmp" --benchmark_out_format=json
    mv "${res}/throughput.json.tmp" "${res}/throughput.json"
  fi

  # 3. Latency matrix, measured pair. Not qualified-vm: metal has no hypervisor.
  if [[ "${steps}" == *" latency "* ]]; then
    for p in 16 64 256; do
      OUT="${res}/latency-p${p}" PAYLOAD="${p}" scripts/run-latency.sh build-release "${measure}" \
        "${machine}" || echo "latency p${p}: some runs not publishable, see files"
    done
  fi

  # 3b. Open-loop rate sweep at 64 B, to test whether open loop at 1 M/s
  #     reads lower than closed loop because of idle time between messages.
  if [[ "${steps}" == *" ratesweep "* ]]; then
    for rate in ${SWEEP_RATES:-500000 1500000 1800000}; do
      OUT="${res}/latency-p64-open-r${rate}" PAYLOAD=64 RATE="${rate}" MODES=open \
        scripts/run-latency.sh build-release "${measure}" "${machine}" ||
        echo "rate ${rate}: some runs not publishable (rate not held?), see files"
    done
  fi

  # 4. Stress plans on the non-isolated cores (isolcpus keeps them off the
  #    measured cores automatically).
  if [[ "${steps}" == *" stress "* ]]; then
    OUT="${res}/stress-release" scripts/run-stress.sh release build-release || true
    OUT="${res}/stress-tsan" TSAN_OPTIONS="halt_on_error=1" scripts/run-stress.sh tsan build-tsan || true
    cat "${res}/stress-release/TOTALS.txt" "${res}/stress-tsan/TOTALS.txt" 2>/dev/null || true
  fi
  ;;

*)
  echo "unknown phase ${phase}" >&2; exit 2 ;;
esac
