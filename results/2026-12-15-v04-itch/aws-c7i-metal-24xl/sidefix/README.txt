Before/after measurement of PR 72 (branchless Add Order side check), 2026-12-16.

before: cbbc702 (built in a git worktree, CMake Release, GCC, portable)
after:  eed1582 (HEAD; build-itch-portable from scripts/itch-bench-box.sh build, GCC Release, portable)
machine: AWS c7i.metal-24xl spot, Intel(R) Xeon(R) Platinum 8488C, Ubuntu 24.04, kernel 7.0.0-1021-aws
compiler: gcc 13.3.0; perf 7.0.14 (user space only)
pinning: core 2 via taskset; no isolcpus; turbo off (intel_pstate no_turbo=1), governor performance
corpus: 5,000,000-order synthetic file from scripts/gen-itch-fixtures.py (no Nasdaq data)
method: 3 rounds; round 1 runs after first, rounds 0 and 2 run before first. Each round per build:
  <build>-r<N>.json            Google Benchmark, filter '/all$|/A$', 3 repetitions, random interleaving, min_time 2s
  <build>-allA-r<N>-perf.csv   perf stat cycles,instructions,branches,branch-misses over BM_LobwireAll/A, 170 iterations
  <build>-allA-r<N>-bench.json the Google Benchmark output of that perf-counted process
host_name in the JSON files is redacted.
