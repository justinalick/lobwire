# Benchmarking methodology

First version, written for v0.1 (the SPSC ring). Extended at each release. Every published
lobwire number must follow this document; a result that does not is labeled as a development
number and is not published as a result.

## What is measured, and with what

| Question | Tool | Unit |
| --- | --- | --- |
| How many items per second can one producer push to one consumer? | `bench/throughput_bench.cpp` (Google Benchmark) | items/s, bytes/s |
| How long does a message take to cross a ring and come back? | `bench/latency/latency_harness.cpp` (custom) | round-trip ns, full distribution |
| Is the ring correct under concurrency? | `stress/spsc_stress.cpp`, TSan | pass counts |

Throughput and latency are never mixed in one table. A queue can win one and lose the other
(batching effects, cache-line ping-pong), and averaging across them hides that.

## Latency harness

### Topology

Two threads, A and B, two rings: A to B and B to A. A sends a message carrying a sequence number
and a timestamp; B copies it back unchanged; A records the round trip. One sample is one round
trip, measured on one clock (A's), so no cross-core clock synchronization is involved.

Results are round-trip times. Half of a round trip is an approximation of one-way latency that
assumes both directions cost the same; it is never reported as one-way latency.

### Clock

| Platform | Counter | Notes |
| --- | --- | --- |
| x86-64 | `RDTSC` fenced with `LFENCE` before and after | Requires an invariant TSC (CPUID leaf 0x80000007, EDX bit 8). The fences cost tens of cycles; that constant cost is inside every sample and is not subtracted. |
| AArch64 | `CNTVCT_EL0` after `ISB` | Constant rate by architecture (`CNTFRQ_EL0`). Apple Silicon has been reported at 24 MHz, about 41.7 ns per tick (to verify on Justin's machine), which limits per-sample resolution there. |

The counter is calibrated against `CLOCK_MONOTONIC_RAW` for 250 ms at startup (raw because it is
not slewed by NTP). The calibrated rate and the resulting resolution are in every output.

**Refusal.** Without an invariant TSC the harness exits with status 3. `--dev` overrides this for
development runs and stamps the output `NOT PUBLISHABLE`. An invariant TSC is necessary but not
sufficient: shared-vCPU guests can report one (the project's cloud build container does). So the
output is also `NOT PUBLISHABLE` when:

- either thread is not pinned (thread B reports its own `pthread_setaffinity_np` result to A
  before the run starts),
- the CPUID hypervisor bit is set and the operator has not passed `--qualified-vm`, which asserts
  that the VM meets the qualification checklist in [HARDWARE.md](HARDWARE.md),
- `--dev` was given,
- memory could not be locked with `mlockall` (or `--no-mlock` was given, as the sanitizer smoke
  tests do),
- any reply carried the wrong sequence number,
- open-loop mode could not sustain at least 99% of the requested rate.
- any sample fell outside the histogram range (1 ns to 10 s) and `hdr_record_value` refused it.
  The output reports `dropped_samples`; it is 0 in every publishable run.

Each reason is listed in the output. `NOT PUBLISHABLE` output never goes into `results/`.

### Core pinning and host setup

Linux: `pthread_setaffinity_np` pins A and B to the cores given by `--cpus A,B`. Choose two
physical cores that are not SMT siblings, and record whether they share L2 or L3. Where the
hardware has them, run both a same-CCX (or same-cluster) and a cross-CCX pair; they are different
results, not noise.

Recorded host setup, not assumed: `isolcpus`, `nohz_full`, and `rcu_nocbs` on the measured cores;
device IRQs moved off them; `performance` governor; turbo and C-state limits. The run script
captures what it can read; anything it cannot read is written as unknown.

macOS: no hard thread affinity is available on Apple Silicon (to verify), so macOS latency results
are reported as indicative only, labeled unpinned, and never quoted as the ARM result.

`mlockall(MCL_CURRENT | MCL_FUTURE)` is attempted on Linux so the measured loop cannot take a page
fault; its success is recorded.

### Warmup

Before recording, the harness runs round trips until both 10^6 round trips and 1 s have passed
(defaults; both are in the output). This touches every slot of both rings, faults in the pages
that `mlockall` did not, trains the branch predictors, and lets the frequency settle. Warmup
samples are discarded and counted.

### Histogram

HdrHistogram_c 0.12.1, 1 ns to 10 s, 3 significant digits, so every value is recorded with at
most 0.1% error. Recording is a counter increment in a preallocated array: no allocation in the
measured loop. Each run writes:

- the percentile distribution (`.hgrm`, HdrHistogram's classic text format), and
- the histogram in HdrHistogram's interval log format (`.hlog`, compressed and base64 encoded),
  which can be merged and re-plotted with standard HdrHistogram tools.

Both files begin with the full machine block. Raw `.hlog` files are committed with results.

### Coordinated omission

Ping-pong is closed loop: A sends the next request only after the previous reply arrives. If the
system stalls for 1 ms once, a closed-loop harness records one slow sample, but a real sender
with its own schedule would have queued requests behind the stall and seen many slow ones. The
closed-loop harness has coordinated with the system to omit them. This is the coordinated
omission problem described by Gil Tene.

lobwire handles it in two ways, both documented in every result:

1. **Closed loop (`--mode closed`)** reports the full distribution, including max, and never
   drops or caps slow samples. It answers "how fast is one isolated round trip", and its tail is
   a lower bound on what a scheduled sender sees.
2. **Open loop (`--mode open --rate R`)** sends message k at the scheduled time
   `t0 + k / R`, or as soon as possible after it if A has fallen behind, and measures latency from
   the scheduled time, not the actual send time. A stall therefore shows up in every message
   scheduled during it. **Tail latency is quoted from this mode.**

The two modes end their timed span at slightly different points. Closed loop takes `t1` after
`try_consume` returns, so the span includes the consumer's release store of its index. Open loop
(default, and every published open-loop run) takes `t1` inside the consume callback, before that
store. `--open-t1 after-pop` makes open loop time the same span as closed loop. The 2026-12-14
[audit rerun](audit-rerun-results.md#open-loop-t1-callback-versus-after-pop-review-item-m4)
measured both: on x86, moving `t1` adds 44 to 74 ns to open-loop p50 and closes most of the
open-versus-closed gap at 64 and 256 bytes, but not at 16 bytes. Rule: compare queues within one
mode with either setting; compare open loop with closed loop only with `after-pop`.

HdrHistogram's expected-interval correction (`hdr_record_corrected_value`) back-fills samples
for a closed-loop run. It is not used: open-loop measurement is possible here, and measuring the
real schedule is better than synthesizing samples from an assumed one.

The rate for open-loop runs is chosen below the closed-loop throughput (so the queue is not
simply saturated) and stated with each result. A run that cannot keep to its rate is
`NOT PUBLISHABLE`.

Development illustration (cloud build container, shared vCPU, `NOT PUBLISHABLE`, shown only to
make the effect concrete): lobwire at 64-byte payload had a closed-loop p99 of about 1 us; the
same queue in open loop at 500,000 messages/s had a p99 of about 120 us. The difference is the
hypervisor's stalls, which closed loop hides.

### Runs and variance

At least 10 independent process runs per configuration. Each run's percentiles are reported,
together with the across-run spread (min and max of each percentile). A single pooled histogram
is not enough on its own: it hides run-to-run variance from layout, frequency, and placement.

### Reported percentiles

p50, p90, p99, p99.9, p99.99, and max, plus min. Never an average alone. A percentile beyond what
the sample count supports (for example p99.99 from fewer than 10^5 samples per run) is not
reported.

## Throughput benchmarks

Google Benchmark, one producer thread and one consumer thread, 2^20 items per iteration, with a
consumer-side checksum so the work cannot be optimized away and a dropped item fails
the benchmark. Payloads of 8, 64, and 256 bytes; capacities 1024 and 65536. Threads are pinned
with `LOBWIRE_BENCH_CPUS=P,C` and the `pinned` counter records whether they were. Repetitions
and aggregates (`--benchmark_repetitions=10`) are required for published numbers, and the
median and spread are reported.

The consumer thread is started once per benchmark and kept spinning between iterations. Each
iteration is timed manually (`UseManualTime`, `steady_clock`) from just before the producer
releases the consumer to just after the consumer reports it has drained every item. Thread
creation and join are outside the timed region. An earlier version created and joined the
consumer inside every timed iteration; on the first bare-metal run (isolated `nohz_full` cores)
its medians sat at almost exactly whole milliseconds with 0.01% spread, consistent with a
tick-quantized wait (not yet confirmed from the raw per-repetition times)
being measured instead of the queue. Those numbers were discarded, not published.

## Baselines

| Queue | Version | How it is consumed | Known differences from lobwire |
| --- | --- | --- | --- |
| rigtorp SPSCQueue | v2.0.1, pinned by tag | native `try_consume` | Pads 128 on x86-64 and AArch64; caches its own index too; runtime capacity with one slack slot. |
| Boost.Lockfree `spsc_queue` | system Boost, version printed in every result | native `consume_one` | No cached remote indices (acquire-loads the other index every operation, checked in 1.83 source); 64-byte padding; one slack slot. |

All three have the same usable capacity (tested in `bench/queues_test.cpp`). Each is driven
through its own cheapest consume path so no baseline pays for an emulated API.

## Machine block

Every result is preceded by: CPU model and microcode, core pair and topology (shared L2/L3, SMT
state), governor and turbo, kernel and boot parameters, compiler and version, full flags, library
versions, counter and calibrated rate, pinning, warmup, sample count, run count, and the exact
command line. The harness prints what it can determine; the run script adds the rest. Machine
identity is given by the IDs in [HARDWARE.md](HARDWARE.md), never by hostname or address.

## Which machines count

See [HARDWARE.md](HARDWARE.md). Shared-vCPU machines, including GitHub-hosted runners and the
project's development VM, never produce published latency or throughput results.
