# v0.2 Hyperliquid parser measurements, 2026-12-14

Produced by `scripts/hl-bench-box.sh` (main at 7e43f52) on AWS spot bare metal in ap-northeast-1:

- `aws-c7i-metal-24xl`: Intel Xeon Platinum 8488C, turbo off, P-state pinned (2.4 GHz), performance governor.
- `aws-c8g-metal-24xl`: Graviton4 (Neoverse-V2), no cpufreq control exposed.

Both: Ubuntu 24.04, kernel 7.0.0-1021-aws, GCC 13.3.0, Release builds (portable and `-march=native`), measured core 2 via `taskset`/`--cpu 2`, 10 throughput repetitions and 10 independent latency process runs of 20 passes each per configuration.

Method notes:

- No `isolcpus`/`nohz_full` on these runs (`isolated:` is empty in MACHINE.txt). The measured core was pinned but shared with normal kernel housekeeping, so tail percentiles include that noise.
- The recording corpus (60 minutes, 10 coins, 90,755 frames) is not in this repository. CORPUS.txt records its frame counts and SHA-256 only. The `synthetic` configurations use the committed fixtures and can be rerun by anyone.
- Redacted before commit: instance hostnames in Google Benchmark JSON (`host_name`), the root PARTUUID in the kernel command line, and local corpus paths (shown as `<recording>`).
