# Hardware

Every published lobwire result names one of the machines below by its ID. A machine is
qualified for latency claims only if its entry says so. Throughput numbers from an
unqualified machine are labeled as development numbers and are not published as results.

## Qualification checklist

A machine is qualified for latency results only if all of these hold:

1. Dedicated physical cores: bare metal, or a VM with dedicated, non-oversubscribed vCPUs.
   Shared-vCPU instances are rejected outright.
2. Invariant TSC reported (`constant_tsc` and `nonstop_tsc` in `/proc/cpuinfo`). The latency
   harness refuses to run without it.
3. The measured cores can be isolated (`isolcpus`, `nohz_full`, `rcu_nocbs`) and device IRQs
   moved off them.
4. Frequency behavior is known and recorded: governor, turbo state, and C-state limits, or a
   documented statement that the guest cannot see or control them.
5. A hiccup test (see below) on an isolated core shows a max gap that is small relative to the
   latencies being claimed, over a run at least as long as the benchmark.

### Hiccup test

A pinned thread reads `CLOCK_MONOTONIC` in a tight loop for 20 s and counts gaps between
consecutive reads. Any gap is time the thread did not run: a timer tick, an interrupt, or the
hypervisor descheduling the vCPU. This bounds what a ping-pong harness on the same core can
observe at the tail.

## dev-vm-1: shared-vCPU cloud VM (NOT QUALIFIED)

Surveyed 2026-12-13. Used for building, unit and stress tests, sanitizer runs, and
development throughput runs only.

| Item | Value |
| --- | --- |
| Type | General-purpose cloud VM, shared (oversubscribed) vCPU |
| Virtualization | KVM (`systemd-detect-virt`: kvm), hypervisor flag set |
| CPU as reported | Intel family 6 model 79 (Broadwell server class); model name and microcode masked by the hypervisor |
| Arch | x86_64, AVX2, BMI2, no AVX-512 |
| Topology | 8 vCPU, 1 socket, 8 cores, 1 thread per core as presented (host SMT state unknown), 1 NUMA node |
| Cache line | 64 bytes (`coherency_line_size`, `LEVEL1_DCACHE_LINESIZE`) |
| Caches as presented | L1d 32 KiB, L1i 32 KiB, L2 4 MiB per vCPU (synthetic), L3 not exposed |
| OS and kernel | Ubuntu 26.04 LTS, Linux 7.0 generic, PREEMPT_DYNAMIC, `CONFIG_HZ=1000` |
| Kernel cmdline | No `isolcpus`, `nohz_full`, or `rcu_nocbs` |
| Clocksource | `kvm-clock` (tsc, hpet, acpi_pm available) |
| Invariant TSC | Not reported (`constant_tsc` and `nonstop_tsc` absent) |
| Frequency control | No cpufreq interface in the guest; governor, turbo, and C-states are invisible and set by the host |
| IRQs | `irqbalance` inactive; legacy IRQs on all CPUs; virtio request queues spread one per CPU (0 to 7) |
| THP | `madvise` (defrag `madvise`) |
| Toolchain | GCC 15.2 |

### Measurements

Steal time: 0.13% averaged since boot; 0 to 2% in 1 s samples on a mostly idle
guest. Low average steal does not mean low tail latency, as the hiccup test shows.

Hiccup test, 20 s per core, idle guest, no isolation, `gcc -O2`:

| Core | Gaps >= 10 us | Gaps >= 100 us | Gaps >= 1 ms | Max gap |
| --- | --- | --- | --- | --- |
| 2 | 29,830 | 696 | 4 | 17.1 ms |
| 5 | 28,981 | 663 | 7 | 5.1 ms |
| 7 | 32,408 | 740 | 1 | 3.5 ms |

(Columns are cumulative counts derived from the raw buckets.) Roughly 1,500 gaps per second of
at least 10 us per core, consistent with the 1000 Hz tick plus host activity, and millisecond
stalls several times per 20 s window.

### Verdict

Not qualified, and no in-guest tuning can fix it. A cross-core SPSC ping-pong on this class of
CPU should be on the order of 100 to 200 ns round trip (estimate, not measured here). This
machine stalls the measuring thread for more than 1 ms several times per 20 s, so p99.9 and
max would measure the hypervisor, not the queue. It also fails the invariant TSC check, so the
harness as specified will refuse to run. `isolcpus` and `nohz_full` would remove the guest
timer tick but not host preemption of a shared vCPU.

## aws-c7i-metal-24xl: AWS c7i.metal-24xl, x86 (QUALIFIED)

First run 2026-12-13, spot, ap-northeast-1. Raw machine block:
[`results/2026-12-13/aws-c7i-metal-24xl/MACHINE.txt`](../results/2026-12-13/aws-c7i-metal-24xl/MACHINE.txt).

| Item | Value |
| --- | --- |
| Type | Bare metal, hypervisor CPUID flag clear |
| CPU | Intel Xeon Platinum 8488C (Sapphire Rapids), family 6 model 143 |
| Topology | 1 socket, 48 cores, SMT on (96 CPUs), 1 NUMA node, L3 105 MiB shared |
| Kernel | Linux 7.0.0-1021-aws, Ubuntu 24.04 |
| Isolation | `isolcpus`, `nohz_full`, `rcu_nocbs` = 2, 50, 4, 52 (measured cores 2 and 4 plus SMT siblings) |
| Frequency | Run 1: governor `performance`, turbo on. Run 2: turbo off, P-state pinned at 2.4 GHz base |
| Invariant TSC | Yes |
| Hiccup, isolated cores | max gap 3.9 us, 0 gaps >= 10 us in 20 s |

Qualified: criteria 1 to 5 hold. With the frequency pinned (run 2) the isolated cores show about
50 gaps per second of 1 to 7 us (none at or above 10 us), cause not identified; see
[v0.1-results.md](v0.1-results.md).

## aws-c8g-metal-24xl: AWS c8g.metal-24xl, ARM (QUALIFIED)

First run 2026-12-13, spot, ap-northeast-1. Raw machine block:
[`results/2026-12-13/aws-c8g-metal-24xl/MACHINE.txt`](../results/2026-12-13/aws-c8g-metal-24xl/MACHINE.txt).

| Item | Value |
| --- | --- |
| Type | Bare metal, hypervisor flag clear |
| CPU | AWS Graviton4 (Arm Neoverse V2) |
| Topology | 1 socket, 96 cores, no SMT, 1 NUMA node, L3 36 MiB shared |
| Kernel | Linux 7.0.0-1021-aws, Ubuntu 24.04 |
| Isolation | `isolcpus`, `nohz_full`, `rcu_nocbs` = 2, 4 |
| Frequency | No cpufreq interface exposed |
| Counter | `cntvct_el0`, 1 GHz architectural |
| Hiccup, isolated cores | max gap 4.4 us, 0 gaps >= 10 us in 20 s |

Qualified: criteria 1 to 5 hold. Stands in for Apple Silicon as the weakly ordered platform
(decision 2026-12-13).

## Other AWS bare-metal candidates

Spot prices observed 2026-12-13 (Linux, lowest AZ, USD per hour, before EBS):

| Instance | CPU generation | ap-northeast-1 | ap-southeast-1 |
| --- | --- | --- | --- |
| c6in.metal | Ice Lake | 0.91 | 1.83 |
| c7i.metal-24xl | Sapphire Rapids | 1.12 | 1.63 |
| c6i.metal | Ice Lake | 1.20 | 2.22 |
| c7a.metal-48xl | AMD Genoa | 1.24 | 5.48 |
| c5.metal | Cascade Lake | 1.29 | 1.44 |

c7a.metal-48xl is the natural machine for the cross-CCX configuration the roadmap asks for.
