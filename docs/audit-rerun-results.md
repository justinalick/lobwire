# Audit rerun: v0.1.1 ring, v0.2 parser, v0.3 decoder on bare metal

One batched bare-metal run on 2026-12-14, after the HFT-style review of v0.1 to v0.3. It reruns
everything the review said was unmeasured or measured the wrong way, on the code that ships now
(commit `13f6604`, version 0.3.1-dev):

- SPSC stress plan on the v0.1.1 ring, on x86 and ARM (it had only been run on v0.1.0).
- SPSC latency for the shipped ring on both machines, including ARM, where the private own index
  had not been measured.
- `--open-t1 after-pop`, to test how much of the open-versus-closed gap is where `t1` is taken.
- SPSC throughput with repetitions interleaved across queues (the v0.1.0 throughput was not).
- v0.2 and v0.3 throughput with interleaved repetitions, shuffled frame order, and a corpus
  larger than the last-level cache, plus the unchecked sbe-tool build.

Short version:

- **Stress: clean on the v0.1.1 ring.** Release 200 of 200 runs and TSan 2000 of 2000 runs, 0
  failures and 0 TSan reports, on both machines.
- **SPSC latency, x86: the v0.1.1 result reproduces.** The shipped ring (128-byte spacing) shows
  no p50 difference from rigtorp at any payload in closed loop and is lower at p99 and p99.9 at
  64 and 256 bytes. **ARM: even with rigtorp**, as in v0.1.0. Boost is slowest everywhere.
- **SPSC throughput: the v0.1.0 headline does not survive.** "1.9x rigtorp at 64 B" was a
  v0.1.0, non-interleaved number. Interleaved, on the v0.1.1 ring, x86 has no winner at 64 B and
  Boost is ahead at capacity 1024. On ARM lobwire leads at 64 and 256 B and rigtorp leads at 8 B.
- **`t1` placement explains part of the open-versus-closed gap, not all of it.** On x86 a gap of
  up to about 80 ns remains at 16 B. On ARM the gap is small either way.
- **v0.2 parser: ARM win holds on every corpus and order (1.39x to 1.68x). x86 stays mixed**: a 3
  to 4 percent loss on the recording in file order, a 2 to 10 percent win shuffled or on the
  large corpus.
- **v0.3 decoder: the win over sbe-tool is its bounds checks.** With `SBE_NO_BOUNDS_CHECK`,
  sbe-tool matches lobwire on x86 native (0.98x over all frames) and beats it on `depth20` and
  `depth` on ARM. lobwire keeps its checks, so the honest claim is: a checked decoder at the
  speed of sbe-tool with checks compiled out, on these synthetic frames. On a corpus larger
  than the cache the decoders are within about 10 percent of each other.

Raw data: [`results/aws-c7i-metal-24xl-audit/`](../results/aws-c7i-metal-24xl-audit/) and
[`results/aws-c8g-metal-24xl-audit/`](../results/aws-c8g-metal-24xl-audit/). Plan:
`scripts/bench-box.sh`, `scripts/hl-bench-box.sh`, `scripts/binance-bench-box.sh` at `13f6604`.
Spend about $8.

## Machines and conditions

| ID | CPU | Cores | Isolation | Frequency |
| --- | --- | --- | --- | --- |
| `aws-c7i-metal-24xl` | Intel Xeon Platinum 8488C (Sapphire Rapids), SMT on | 2 and 4 (SPSC), 2 (parsers) | `isolcpus`, `nohz_full`, `rcu_nocbs` on 2, 4 and SMT siblings 50, 52 | governor `performance`, turbo off, P-state pinned, 2.4 GHz |
| `aws-c8g-metal-24xl` | AWS Graviton4 (Neoverse V2), no SMT | same | same flags on 2, 4 | no cpufreq interface exposed |

EC2 spot bare metal, Ubuntu 24.04, Linux 7.0.0-1021-aws, GCC 13.3.0 `-O3 -DNDEBUG` (Release),
Clang 18.1.3 for TSan. A first attempt ran before the isolation reboot had taken effect; it was
discarded and everything was rerun after the kernel command line was verified. Every SPSC latency
file (360 per machine) is `publishable: yes`, with `dropped_samples: 0` and `pinning: A=cpu2
B=cpu4`. The ARM latency headers print `cpu: unknown` (no model name in `/proc/cpuinfo`); the model
is in `MACHINE-spsc.txt`. Each phase's machine record is `MACHINE-spsc.txt`, `MACHINE-hl.txt`, or
`MACHINE-binance.txt`.

The v0.2 and v0.3 bare-metal runs had no core isolation. Absolute numbers here are therefore not
comparable to those runs; only rankings within this run are.

**Hiccup** (20 s per core): isolated cores 2 and 4 saw 2 to 5 gaps of at least 1 us, max 6.2 us
(x86) and 6.3 us (ARM), none at or above 10 us. Unisolated core 0 saw about 20,000 such gaps on
both, max 133 us (x86) and 899 us (ARM).

## Stress, v0.1.1 ring

Same plan as v0.1.0 (issue #14): 20 configurations, Release 10 runs x 10^9 items each, TSan 100
runs x 10^7 items each. Logs in `stress-release/` and `stress-tsan/`, each recording commit
`13f6604`.

| Machine | Release | TSan |
| --- | --- | --- |
| x86 (c7i) | 200 of 200 passed, 0 failures | 2000 of 2000 passed, 0 failures, 0 TSan reports |
| ARM (c8g) | 200 of 200 passed, 0 failures | 2000 of 2000 passed, 0 failures, 0 TSan reports |

## SPSC latency

10 interleaved runs per queue, payload, and mode, 10^7 recorded round trips per run, capacity
1024, open loop at 1 M msgs/s (every run held its rate). Median over runs, ns, p50 / p99 / p99.9.
`lobwire128` and `lobwire64` are the current `SpscRing` (private own index) at `PadBytes` 128 and
64. **Shipped default: 128 on x86-64, 64 on ARM** (bold).

### x86 (c7i), closed loop

| Queue | 16 B | 64 B | 256 B |
| --- | --- | --- | --- |
| **lobwire128** | 563 / 660 / 740 | 546 / 680 / 702 | 630 / 730 / 814 |
| lobwire64 | 554 / 708 / 764 | 529 / 747 / 830 | 664 / 869 / 936 |
| rigtorp | 539 / 710 / 774 | 561 / 736 / 805 | 646 / 830 / 928 |
| Boost | 650 / 760 / 818 | 754 / 918 / 957 | 804 / 932 / 955 |

### ARM (c8g), closed loop

| Queue | 16 B | 64 B | 256 B |
| --- | --- | --- | --- |
| **lobwire64** | 302 / 386 / 388 | 313 / 364 / 370 | 324 / 372 / 382 |
| lobwire128 | 316 / 341 / 366 | 314 / 392 / 422 | 322 / 411 / 422 |
| rigtorp | 315 / 369 / 378 | 339 / 363 / 376 | 325 / 386 / 430 |
| Boost | 398 / 468 / 484 | 410 / 484 / 496 | 426 / 505 / 526 |

Max per run: x86 1.4 to 2.1 us for every queue. ARM about 7 us in most configurations of every queue, which
matches the 6.3 us gap the hiccup test saw on the same isolated cores: a machine event, not a
queue property. Open-loop tables are in the raw data.

### How big are the differences?

Share of the 10x10 run pairs where the shipped ring is faster (ties count half), 95% bootstrap
interval ([`scripts/p-superiority.py`](../scripts/p-superiority.py), 10,000 resamples, fixed
seed). Bold where the interval excludes 0.5.

| Shipped ring vs rigtorp | Pct | 16 B | 64 B | 256 B |
| --- | --- | --- | --- | --- |
| x86, closed | p50 | 0.32 [0.10, 0.58] | 0.71 [0.45, 0.91] | 0.61 [0.34, 0.86] |
| | p99 | 0.75 [0.50, 0.95] | **0.79 [0.54, 1.00]** | **1.00** |
| | p99.9 | 0.65 [0.38, 0.90] | **0.91 [0.76, 1.00]** | **1.00** |
| x86, open | p50 | 0.39 [0.15, 0.66] | 0.70 [0.44, 0.92] | **0.76 [0.51, 0.95]** |
| | p99 | **0.79 [0.56, 0.96]** | **0.75 [0.51, 0.95]** | **0.95 [0.84, 1.00]** |
| | p99.9 | 0.55 [0.27, 0.81] | **0.83 [0.62, 1.00]** | **0.87 [0.65, 1.00]** |
| ARM, closed | p50 | 0.66 [0.38, 0.88] | **0.87 [0.67, 1.00]** | 0.60 [0.32, 0.85] |
| | p99 | 0.49 [0.22, 0.75] | 0.61 [0.32, 0.86] | 0.66 [0.37, 0.89] |
| | p99.9 | 0.48 [0.22, 0.74] | 0.62 [0.33, 0.86] | **0.99 [0.97, 1.00]** |
| ARM, open | p50 | 0.56 [0.30, 0.81] | 0.39 [0.14, 0.66] | **0.76 [0.52, 0.95]** |
| | p99 | 0.33 [0.10, 0.58] | 0.68 [0.42, 0.91] | 0.45 [0.18, 0.72] |
| | p99.9 | 0.34 [0.11, 0.60] | 0.64 [0.37, 0.89] | 0.58 [0.33, 0.83] |

Against Boost the shipped ring is faster at every payload, mode, and percentile on both machines
(shares 0.80 to 1.00, every interval above 0.5).

This table makes 36 comparisons. At a 95% level about two would cross 0.5 by chance, and several
bold cells sit right at the edge (lower bound 0.51 to 0.56). **What is claimed:** on x86, a lower
p99 and p99.9 than rigtorp at 64 and 256 bytes in both modes (the same pattern as v0.1.1 run 4,
now on a second session), and no p50 difference shown in closed loop. On ARM, no consistent
difference from rigtorp; the isolated wins (64 B closed p50, 256 B closed p99.9) are not claimed
as a pattern.

**Padding on ARM.** 64 versus 128 bytes on the private-index ring: no p50 difference at any
payload; at 64 and 256 B the tails favor 64 (p99.9 0.78 [0.54, 0.95] at 64 B; p99 0.82 [0.61,
0.98] and p99.9 0.84 [0.63, 1.00] at 256 B), and 128 is never ahead. ARM keeps 64. On x86 the
128-byte default is again ahead at 256 B (p99 1.00) and not behind anywhere.

This closes the open question from v0.1.1 about the private index on ARM in one sense only: the
shipped ARM ring is even with rigtorp. There was no v0.1.0-layout queue in this run, so the effect
of the private index itself on ARM is still not isolated.

## Open-loop `t1`: callback versus after-pop (review item M4)

Closed loop takes `t1` after `try_consume` returns; open loop by default takes it inside the
consume callback, before the consumer's release store. `--open-t1 after-pop` makes the open-loop
span the same as closed loop. Median p50 over 10 runs, ns: closed / open (callback) / open
(after-pop).

| Queue | 16 B | 64 B | 256 B |
| --- | --- | --- | --- |
| x86 lobwire128 | 563 / 441 / 485 | 546 / 446 / 518 | 630 / 554 / 628 |
| x86 rigtorp | 539 / 432 / 486 | 561 / 488 / 533 | 646 / 612 / 634 |
| x86 Boost | 650 / 590 / 636 | 754 / 684 / 692 | 804 / 698 / 842 |
| ARM lobwire64 | 302 / 286 / 308 | 313 / 308 / 300 | 324 / 294 / 305 |
| ARM rigtorp | 315 / 292 / 290 | 339 / 292 / 312 | 325 / 302 / 312 |
| ARM Boost | 398 / 344 / 348 | 410 / 343 / 378 | 426 / 368 / 384 |

On x86, moving `t1` adds 44 to 74 ns to the shipped ring's open-loop p50 and closes most of the gap
at 64 and 256 B, but at 16 B open loop is still 78 ns below closed (rigtorp: 53 ns). On ARM the
open-versus-closed gap is under 50 ns for the two fast queues with either `t1`. So the v0.1 finding
"open loop is faster than closed loop" was partly a measurement-span difference, and partly
something else that is still unexplained on x86 at small payloads. Queue-versus-queue comparisons
within one mode are not affected; comparisons across modes must use `after-pop`.

## SPSC throughput

Million items per second, min / median / max of 10 repetitions, repetitions interleaved across
queues (`--benchmark_enable_random_interleaving`), producer and consumer pinned to cores 2 and 4.

### x86 (c7i)

| Payload, capacity | lobwire pad 64 | lobwire pad 128 | rigtorp | Boost |
| --- | --- | --- | --- | --- |
| 8 B, 1024 | 13.3 / 17.0 / 21.9 | 19.3 / 21.1 / 23.6 | 16.8 / 17.4 / 17.7 | 15.8 / 19.5 / 85.8 |
| 64 B, 1024 | 5.6 / 6.5 / 7.3 | 5.2 / 6.3 / 7.7 | 5.1 / 5.2 / 9.8 | 6.3 / 7.5 / 9.3 |
| 256 B, 1024 | 6.8 / 9.5 / 15.0 | 8.8 / 14.3 / 57.3 | 6.7 / 7.6 / 46.6 | 5.8 / 6.2 / 6.8 |
| 8 B, 65536 | 14.2 / 21.4 / 22.5 | 13.2 / 20.5 / 22.1 | 17.0 / 17.5 / 18.4 | 14.1 / 17.3 / 26.5 |
| 64 B, 65536 | 5.9 / 7.5 / 10.0 | 6.4 / 7.9 / 16.1 | 6.5 / 12.3 / 27.5 | 7.3 / 8.6 / 10.2 |

### ARM (c8g)

| Payload, capacity | lobwire pad 64 | lobwire pad 128 | rigtorp | Boost |
| --- | --- | --- | --- | --- |
| 8 B, 1024 | 83.6 / 91.0 / 123.4 | 71.1 / 90.2 / 123.5 | 102.2 / 106.1 / 107.0 | 8.5 / 9.2 / 10.6 |
| 64 B, 1024 | 127.8 / 133.2 / 137.2 | 126.5 / 133.6 / 140.4 | 22.1 / 24.8 / 137.4 | 8.9 / 9.3 / 10.1 |
| 256 B, 1024 | 52.3 / 79.7 / 80.8 | 54.8 / 80.5 / 81.3 | 22.2 / 63.0 / 79.4 | 8.4 / 8.9 / 9.1 |
| 8 B, 65536 | 83.8 / 87.6 / 98.6 | 75.2 / 87.8 / 97.0 | 101.7 / 107.2 / 108.4 | 8.5 / 10.1 / 11.2 |
| 64 B, 65536 | 156.5 / 161.5 / 173.4 | 152.8 / 163.3 / 171.2 | 21.3 / 26.6 / 171.2 | 8.2 / 9.3 / 10.2 |

Share of repetition pairs where the shipped ring has the higher throughput, 95% bootstrap
interval:

| Payload, capacity | x86 vs rigtorp | x86 vs Boost | ARM vs rigtorp | ARM vs Boost |
| --- | --- | --- | --- | --- |
| 8 B, 1024 | **1.00** | 0.63 [0.34, 0.90] | **0.10 [0.00, 0.30]** | **1.00** |
| 64 B, 1024 | 0.80 [0.50, 1.00] | **0.22 [0.05, 0.45]** | **0.90 [0.70, 1.00]** | **1.00** |
| 256 B, 1024 | **0.88 [0.68, 1.00]** | **1.00** | **0.92 [0.73, 1.00]** | **1.00** |
| 8 B, 65536 | 0.70 [0.40, 1.00] | 0.60 [0.33, 0.87] | **0.00** | **1.00** |
| 64 B, 65536 | 0.26 [0.06, 0.52] | 0.39 [0.13, 0.68] | **0.85 [0.62, 1.00]** | **1.00** |

What this supports:

- **The v0.1.0 claim "at 64 B, about 1.4x Boost and 1.9x rigtorp" does not hold for the shipped
  ring when queues are interleaved.** On x86 at 64 B, Boost has the higher throughput at capacity
  1024 (lobwire's share 0.22, interval below 0.5) and no difference is shown at 65536. The v0.1.0
  run measured 11.1 M items/s at 64 B, 1024; this run measured 6.3 to 6.5. Different code,
  different session, and back-to-back versus interleaved repetitions all changed at once, so this
  run cannot say which of them moved the number. Whether the private own index costs x86
  throughput is open; testing it needs a same-session A/B with the v0.1.0 layout.
- **ARM:** the shipped ring leads rigtorp at 64 and 256 B and leads Boost by 9x to 17x everywhere;
  rigtorp leads at 8 B (about 106 vs 89 M/s). rigtorp's 64 B rows are bimodal (21 to 171 M/s), so
  its medians understate its best case.
- **x86 medians are 5 to 21 M/s**, roughly 10x below ARM. The x86 numbers sit in the
  regime where producer and consumer contend for the same lines on every item, and the benchmark
  does not control which regime a repetition lands in (see v0.1 run 2). This is an observation;
  the cause of the x86-versus-ARM gap was not measured.

## v0.2 Hyperliquid parser

Throughput ratio, lobwire over simdjson (above 1.00 means lobwire is faster), median of 10
interleaved repetitions, file order / shuffled order. Recording: the private 1-hour recording
(90,755 frames, sha256 in `CORPUS.txt`, not in the repository). Synthetic: committed fixtures.
Large: synthetic, 40x the fixture mix (200,000 frames, about 200 MB, larger than L3).

| Corpus, build | all | l2Book | trades | bbo |
| --- | --- | --- | --- | --- |
| c7i recording, portable | 0.97 / 1.02 | 0.91 / 0.92 | 1.16 / 1.15 | 0.94 / 0.99 |
| c7i recording, native | 0.96 / 1.02 | 0.89 / 0.90 | 1.22 / 1.22 | 0.97 / 1.03 |
| c7i synthetic, native | 1.04 / 1.05 | 0.86 / 0.86 | 1.23 / 1.21 | 1.07 / 1.08 |
| c7i large, native | 1.05 / 1.10 | 0.84 / 0.86 | 1.22 / 1.25 | 0.97 / 1.00 |
| c8g recording, portable | 1.57 / 1.49 | 1.53 / 1.52 | 1.65 / 1.59 | 1.63 / 1.54 |
| c8g recording, native | 1.51 / 1.45 | 1.42 / 1.41 | 1.61 / 1.55 | 1.52 / 1.46 |
| c8g synthetic, native | 1.51 / 1.50 | 1.40 / 1.41 | 1.56 / 1.56 | 1.51 / 1.54 |
| c8g large, native | 1.53 / 1.48 | 1.41 / 1.39 | 1.61 / 1.55 | 1.49 / 1.42 |

The portable synthetic and large rows give the same ranking per channel as the native ones; all rows are in the raw data.

Latency, recording, native, median of 10 runs, ns (p50 / p99 / p99.9), lobwire vs simdjson:

| Channel | c7i | c8g |
| --- | --- | --- |
| all | 391 / 4907 / 9847 vs 384 / 5057 / 11847 | 196 / 2373 / 5925 vs 274 / 3295 / 9143 |
| l2Book | 4645 / 5461 / 5707 vs 4195 / 6931 / 7651 | 2307 / 2525 / 2626 vs 3222 / 3476 / 3573 |
| trades | 512 / 8263 / 46623 vs 533 / 9587 / 54831 | 253 / 4887 / 28943 vs 375 / 7661 / 45087 |
| bbo | 378 / 517 / 569 vs 376 / 470 / 838 | 192 / 247 / 268 vs 269 / 323 / 346 |

These reproduce the v0.2 findings: on ARM lobwire is lower at every channel and percentile in all
10 runs; on x86 its p50 is higher on `l2Book` and `all` in all 10 runs and its p99 and p99.9 are
lower, except `bbo` p99, where simdjson is lower in all 10 runs.

What changes: the x86 "small loss on the real traffic mix" is specific to the recording in file
order (0.96x to 0.97x). Shuffled, the same frames give 1.02x, and the synthetic and large corpora
give 1.04x to 1.10x. The `l2Book` loss (0.84x to 0.92x) and the `trades` win (1.15x to 1.25x) hold
on every corpus and order. Why file order favors simdjson on x86 was not measured; branch history
from runs of same-shaped frames is a candidate, consistent with the misprediction finding in v0.2,
but unverified.

## v0.3 Binance SBE decoder

All frames are synthetic (see [v0.3 results](v0.3-results.md)). Throughput ratio, lobwire over
the baseline, median of 20 (fixture corpus) or 10 (large: 10^6 frames, larger than L3)
interleaved repetitions, file order / shuffled order.

| Baseline, corpus, build | all | trade | bestBidAsk | depth20 | depth |
| --- | --- | --- | --- | --- | --- |
| sbe-tool, fixtures, c7i native | 1.19 / 1.18 | 1.16 / 1.16 | 0.90 / 0.91 | 1.65 / 1.66 | 1.22 / 1.25 |
| sbe-tool unchecked, fixtures, c7i native | **0.98 / 0.99** | 1.03 / 1.03 | 0.91 / 0.90 | **1.00 / 1.01** | **0.97 / 0.98** |
| sbe-tool, large, c7i native | 1.03 / 1.05 | 0.98 / 0.92 | 0.89 / 0.91 | 1.41 / 1.62 | 1.06 / 1.31 |
| sbe-tool unchecked, large, c7i native | 0.99 / 0.89 | 0.93 / 0.86 | 0.89 / 0.91 | 0.98 / 1.00 | 0.98 / 1.02 |
| sbe-tool, fixtures, c7i portable | 1.75 / 1.60 | 2.12 / 2.14 | 0.90 / 0.87 | 1.52 / 1.52 | 1.64 / 1.66 |
| sbe-tool unchecked, fixtures, c7i portable | 1.50 / 1.40 | 2.01 / 2.04 | 0.81 / 0.83 | 1.10 / 1.10 | 1.43 / 1.44 |
| sbe-tool, fixtures, c8g native | 1.20 / 1.12 | 1.39 / 1.41 | 0.90 / 0.93 | 1.34 / 1.35 | 1.28 / 1.28 |
| sbe-tool unchecked, fixtures, c8g native | 1.09 / 1.01 | 1.47 / 1.48 | 0.85 / 0.86 | **0.93 / 0.94** | **0.94 / 0.94** |
| sbe-tool, large, c8g native | 1.01 / 1.08 | 1.06 / 1.06 | 0.93 / 0.87 | 1.16 / 1.36 | 1.03 / 1.17 |
| sbe-tool unchecked, large, c8g native | 0.92 / 1.01 | 1.02 / 1.03 | 0.94 / 0.87 | 0.97 / 0.99 | 0.96 / 1.02 |
| sbe-tool, fixtures, c8g portable | 1.04 / 1.03 | 1.33 / 1.34 | 0.93 / 0.93 | 1.01 / 1.01 | 1.03 / 1.02 |

Findings:

1. **The group-loop win is sbe-tool's bounds checks.** v0.3 attributed lobwire's `depth20` and
   `depth` wins to sbe-tool checking bounds on every group `next()` and called that a hypothesis.
   With the checks compiled out, the native `depth20` ratio falls from 1.65x to 1.00x on x86 and
   from 1.34x to 0.93x on ARM. The hypothesis is supported. lobwire still validates every frame and
   rejects malformed ones; unchecked sbe-tool reads out of bounds on them. So lobwire is a checked
   decoder running at about the speed of the unchecked one on x86 native, and 5 to 7 percent slower
   than it on ARM group templates.
2. **`trade` is not explained by checks.** lobwire stays 1.03x (x86 native) to 1.47x (ARM native)
   ahead of unchecked sbe-tool on `trade`. Not investigated.
3. **The shipped claim narrows on a corpus larger than the cache.** On 10^6 frames (native builds) the
   `all` ratio against checked sbe-tool is 1.01x to 1.08x, and against unchecked 0.89x to 1.01x. Decoding there
   is bound by memory, not by the decoder. `depth20` keeps a 1.16x to 1.62x lead over checked
   sbe-tool.
4. **`bestBidAsk` still loses** (0.81x to 0.94x on every row), as v0.3 predicted.
5. **The c8g portable advantage is smaller than v0.3 reported** (`all` 1.04x here, 1.10x then).
   Different session and isolation, so not a like-for-like comparison; the ranking per template
   is unchanged.

Latency, fixtures, native, median of 10 runs, ns (p50 / p99 / p99.9), lobwire vs checked sbe-tool:

| Template | c7i | c8g |
| --- | --- | --- |
| all | 41 / 80 / 150 vs 39 / 88 / 218 | 24 / 52 / 110 vs 24 / 57 / 178 |
| trade | 41 / 67 / 82 vs 40 / 68 / 73 | 24 / 36 / 42 vs 24 / 38 / 44 |
| bestBidAsk | 33 / 45 / 48 vs 33 / 44 / 48 | 22 / 26 / 31 vs 22 / 27 / 30 |
| depth20 | 62 / 81 / 85 vs 73 / 90 / 93 | 41 / 55 / 59 vs 48 / 59 / 62 |
| depth | 53 / 147 / 160 vs 53 / 216 / 226 | 31 / 106 / 118 vs 33 / 174 / 194 |

Counter overhead (about 20 ns) is in every sample. The v0.3 latency findings reproduce: `depth20`
p50 and the `depth` tails are lower in all 10 runs on both machines; x86 `all` p50 is 2 ns higher
in all 10 runs; x86 `trade` p99.9 is higher (82 vs 73). The latency binary has no unchecked row.

## Limitations

- One machine per architecture, one day, one availability zone; a second session for the SPSC
  latency claims, a first for everything else listed here.
- 10 runs per configuration. The percentile bootstrap runs somewhat narrow at n = 10, and the SPSC
  table makes many comparisons; borderline cells are reported but not claimed.
- The HL recording is private and not redistributed; anyone can rerun the synthetic and large
  rows from the committed generator.
- The large HL corpus's `CORPUS.txt` names the build directory it was generated into
  (`build-hl-corpus-x40`); that directory is git-ignored and regenerated by the script.
- Throughput regime (near-empty versus filled queue) is still not controlled in the SPSC
  throughput benchmark.

## Reproduce

```
scripts/bench-box.sh deps && scripts/bench-box.sh isolate   # then reboot
scripts/bench-box.sh build
OPEN_T1="callback after-pop" scripts/bench-box.sh run <machine-id>   # after build
scripts/hl-bench-box.sh build|run <machine-id> <corpus-dir>
scripts/binance-bench-box.sh deps|build|run <machine-id>
scripts/p-superiority.py results/<machine-id>/latency-p64 lobwire128 rigtorp --mode closed
```
