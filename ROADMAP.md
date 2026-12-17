# lobwire roadmap

## Purpose

lobwire is a public C++20 implementation of a market data path from wire to book: a socket, a
feed-specific parser, a lock-free single-producer single-consumer ring, and an order book, each
benchmarked in isolation and end to end. It is written for engineers who build low-latency
trading systems and for anyone evaluating whether its author understands that work. "Done" means
every component is correct under sanitizers and stress, every performance claim is backed by a
reproducible measurement on documented hardware against a named baseline, and the methodology
and results (including the ones where lobwire loses) are published in the repository.

## Principles

1. **Correctness before speed.** No optimization lands without a test that proves the code is
   still correct. Sanitizer and stress failures block a release; slow code does not.
2. **Every claim is backed by a reproducible measurement.** A claim in a README, write-up, or
   commit message links to the benchmark, the raw data, and the command that produced it.
3. **Null and losing results are published.** If a baseline wins, the write-up says so and
   explains why.
4. **Hardware and methodology are documented.** Every result records CPU model, core pinning,
   compiler and flags, OS and kernel, and run count. Shared-vCPU machines are not valid for
   latency claims.
5. **No allocation, locks, or exceptions on the hot path.** Hot-path code is marked as such in
   comments, and the rule is enforced by review and, where possible, by tests (for example a
   test that fails if the global allocator is called inside the measured region).

## Releases

### v0.1 SPSC ring buffer

**Goal.** A bounded, lock-free SPSC ring whose memory ordering can be defended line by line, that
is TSan-clean and stress-tested on x86 and ARM, with a latency harness and a write-up comparing
it against two established implementations.

**Status.** v0.1.0 released 2026-12-13, v0.1.1 (private own index, 128-byte spacing on x86-64)
2026-12-14. Boxes below are checked where the work exists in the repository. The full stress
plan passed on the v0.1.1 ring on bare-metal x86 and Graviton on 2026-12-14 (commit `13f6604`,
[audit rerun](docs/audit-rerun-results.md)); CI also runs a short stress pass on x86-64 and
AArch64 on every push. Apple Silicon runs are deferred.

#### Deliverables

- [x] `include/lobwire/spsc_ring.hpp`: header-only `lobwire::SpscRing<T, Capacity>`.
- [x] `docs/SPSC_DESIGN.md`: every design decision below, with the reason and the alternative
      rejected.
- [x] Unit tests (GoogleTest) covering the behavior in the test plan.
- [x] Stress test binary, run in CI under TSan on x86-64 and AArch64, and on bare-metal x86 and
      Graviton for v0.1.0 and v0.1.1.
- [x] Throughput benchmarks (Google Benchmark).
- [x] Ping-pong latency harness (custom) with HdrHistogram output.
- [x] Baseline adapters for rigtorp SPSCQueue and Boost.Lockfree `spsc_queue`.
- [x] `docs/METHODOLOGY.md`, first version (see cross-cutting tracks).
- [x] `results/2026-12-13*/`: raw histograms, machine descriptions, and logs (one directory per
      run; run scripts in `scripts/`).
- [x] `docs/v0.1-results.md`: the write-up.
- [x] Git tag `v0.1.0`.

#### Queue design decisions to document

Each item gets a section in `docs/SPSC_DESIGN.md` stating the choice, why it is correct, and
what it costs.

- [x] **Index representation.** Monotonic 64-bit counters masked on access versus wrapped
      indices. Document the overflow argument (2^64 increments is not reachable in practice) and
      how full versus empty is distinguished without wasting a slot.
- [x] **Capacity.** Compile-time power of two, enforced with `static_assert`, so index wrap is a
      mask rather than a modulo. Document whether runtime capacity is worth supporting (default:
      no).
- [x] **Memory ordering, per atomic.** For each load and store: the order used, the
      happens-before edge it creates, and why a weaker order would be wrong. Expected shape:
      producer publishes the slot with a `release` store of the write index; consumer observes it
      with an `acquire` load; symmetric for the read index; each side reads its own index with
      `relaxed`. Every line is justified against the C++20 memory model, not against x86 TSO.
- [x] **Cached remote indices.** Producer keeps a local copy of the read index and only reloads
      it (acquire) when the ring looks full; consumer does the same for the write index. Document
      the reduction in cross-core cache line traffic and the correctness argument (a stale cache
      is always conservative).
- [x] **False-sharing padding.** Hardcoded per architecture and commented: 64 bytes on
      AArch64, 128 bytes on x86-64 since v0.1.1, chosen by measurement (see
      [docs/v0.1-results.md](docs/v0.1-results.md)).
- [x] **Slot storage.** Uninitialized storage with placement new and explicit destruction versus
      requiring default-constructible `T`. Document object lifetime rules, `std::launder` needs,
      and the requirement on `T` (at minimum nothrow move construction).
- [x] **API shape.** `try_push` / `try_pop` (non-blocking, bool result), and whether to offer
      in-place `front()` / `pop()` to avoid a copy. No blocking API in v0.1.
- [x] **Destruction.** Destructor drains and destroys remaining elements; document that it must
      not run concurrently with either side.
- [x] **What is not provided.** No MPSC, no dynamic resize, no blocking wait, no batching in
      v0.1. Batching may be measured as a later experiment.

#### Test plan

- [x] Empty ring: `try_pop` fails; `size` (if provided) is 0.
- [x] Full ring: exactly `Capacity` pushes succeed, the next fails.
- [x] FIFO order preserved across many wraparounds (push/pop counts well beyond `Capacity`).
- [x] Index wraparound near `UINT64_MAX`, tested by a test-only constructor or hook that starts
      the counters near the limit.
- [x] Non-trivial `T`: a type that counts constructions and destructions; every constructed
      object is destroyed exactly once, including objects left in the ring at destruction.
- [x] Move-only `T` (for example `std::unique_ptr<int>`) compiles and works.
- [x] `static_assert` coverage: non-power-of-two capacity fails to compile (checked with a
      compile-failure test or a `requires` clause test).
- [x] Hot-path allocation check: a test that replaces global `operator new` and fails if it is
      called during push/pop.

#### Stress plan

- [x] Two threads, one producer and one consumer, transferring a strictly increasing sequence;
      the consumer asserts every value is exactly previous + 1. Any gap, duplicate, or reorder
      fails.
- [x] Payload that spans more than one cache line (for example 128 bytes with a checksum) to
      detect torn reads.
- [x] Capacities swept over at least {1, 2, 64, 1024, 65536} (capacity 1 and 2 stress the
      full/empty edge on nearly every operation).
- [x] Randomized delays (spin or yield) injected on either side to vary interleavings.
- [x] **Release builds:** 10^9 items per run, at least 10 runs per capacity, on x86 Linux and on
      ARM (ARM's weaker memory model is the point of the ARM run). Done for v0.1.0 and v0.1.1 on
      bare-metal x86 and Graviton. Apple Silicon deferred.
- [x] **TSan builds:** at least 10^7 items per run, at least 100 runs per capacity, on x86 Linux
      and on ARM. Zero TSan reports. Done for v0.1.0 and v0.1.1.
- [x] Record per-platform pass counts in the write-up.

#### Latency harness design

- [x] **Topology.** Ping-pong between two threads over two rings (A to B, B to A). One sample is
      one round trip measured on thread A. Report round-trip time; do not report RTT/2 as
      one-way latency without saying it is an approximation.
- [x] **Core pinning.** Linux: `pthread_setaffinity_np` to two physical cores, on distinct cores
      not SMT siblings, and record whether they share an L2 or L3. Run a same-CCX/same-cluster
      and a cross-CCX/cross-cluster configuration where the hardware has them. Recommended host
      setup (recorded, not assumed): `isolcpus`/`nohz_full` on the measured cores, `performance`
      governor, turbo state recorded.
- [ ] **macOS limitation (to verify; deferred with Apple Silicon runs).** macOS does not expose hard thread-to-core affinity on
      Apple Silicon. ARM latency numbers from macOS are therefore reported as indicative only;
      a valid ARM latency claim needs Linux on ARM hardware with pinning.
- [x] **Clock.** x86: invariant TSC via `rdtsc`/`rdtscp` with fences as needed, calibrated
      against `CLOCK_MONOTONIC_RAW` at startup; the harness refuses to run if invariant TSC is not
      reported. ARM: `CNTVCT_EL0`. Document timer resolution per platform; Apple Silicon's
      counter is reported to run at 24 MHz, about 42 ns per tick (to verify on the target
      machine), which limits per-sample resolution there.
- [x] **Histogram.** HdrHistogram (HdrHistogram_c, exact release tag pinned when added) with 3
      significant digits, range 1 ns to 10 s. Raw histogram logs are committed with results.
- [x] **Warmup.** Discard a fixed warmup period (default 1 s or 10^6 round trips, whichever is
      longer) before recording, and state it. Page-fault all memory and touch the rings before
      warmup.
- [x] **Coordinated omission.** Ping-pong is closed-loop: the next request is not sent until the
      previous reply arrives, so a stall delays every later request and a naive harness hides
      it. Two mitigations, both documented: (1) a closed-loop mode that reports the full
      distribution including max and never drops slow samples; (2) an open-loop mode where the
      producer sends on a fixed schedule and latency is measured from the scheduled send time,
      not the actual send time. Results from mode 2 are the ones quoted for tail latency. Using
      HdrHistogram's expected-interval correction is documented as an alternative and not used
      unless mode 2 is impossible.
- [x] **Runs.** At least 10 independent process runs per configuration; report each run's
      percentiles and the across-run spread (min and max of each percentile), not only a pooled
      histogram.
- [x] **Throughput.** Separate Google Benchmark suite for items per second at several payload
      sizes. Throughput and latency are never mixed in one table.

#### Results table format

One table per (machine, core pair, payload size, mode). Times in nanoseconds, round trip.

| Queue | Capacity | p50 | p99 | p99.9 | p99.99 | max | samples per run | runs |
|-------|----------|-----|-----|-------|--------|-----|-----------------|------|
| lobwire SpscRing | | | | | | | | |
| rigtorp SPSCQueue (tag) | | | | | | | | |
| Boost.Lockfree spsc_queue (version) | | | | | | | | |

Each table is preceded by a machine block: CPU model, microcode, core pair and topology, SMT
state, governor and turbo, kernel, compiler and version, full flags, library versions, run count,
warmup, and the exact command line.

#### Acceptance criteria

- Unit tests pass under GCC and Clang in Release, ASan+UBSan, and TSan CI jobs.
- Release stress: 10 runs of 10^9 items per capacity pass with zero ordering errors on x86 Linux
  and on Apple Silicon.
- TSan stress: 100 runs of 10^7 items per capacity with zero TSan reports on x86 Linux and on
  ARM.
- Hot-path allocation test passes.
- p50/p99/p99.9/p99.99/max reported for lobwire and both baselines, at least 10 runs each, on at
  least one dedicated-CPU x86 Linux machine with pinned cores, with the full machine block.
- Every atomic operation in `spsc_ring.hpp` has a comment naming its memory order and the reason.
- Write-up published, including any configuration where a baseline wins.

#### Baselines

- rigtorp SPSCQueue (github.com/rigtorp/SPSCQueue), pinned to an exact tag. Verified 2026-12-13:
  latest tag v2.0.1; it uses acquire/release indices with cached remote indices, and pads to 128
  bytes on x86-64 and AArch64.
- Boost.Lockfree `spsc_queue`, pinned to an exact Boost release (to verify: current release and
  whether it caches remote indices).

#### Out of scope

MPSC or MPMC queues, blocking or futex-based waiting, dynamic resizing, shared-memory
(inter-process) rings, and any parser or socket code.

#### Risks and open questions

- **64-byte padding is likely wrong for both test platforms.** Intel's adjacent-line prefetcher
  pulls 64-byte lines in pairs, and Apple Silicon reports a 128-byte cache line
  (`hw.cachelinesize`, to verify on the target machine). rigtorp pads to 128 on both. With 64,
  lobwire may lose to rigtorp for a reason unrelated to its design, which confounds the
  comparison. Proposal: measure 64 versus 128 on both platforms before v0.1 ships and let the
  data decide; if 64 stays, the write-up states the cost.
- Apple Silicon cannot pin threads (to verify), so ARM latency results may be noisy or invalid.
  Decide whether to rent Linux ARM bare metal for v0.1 or defer ARM latency to a later release.
- Access to a dedicated-CPU x86 Linux machine is a hard dependency for the acceptance criteria.
  Not yet arranged.
- TSan does not model all fence-based synchronization; this design avoids standalone fences, but
  any future use of `std::atomic_thread_fence` needs a note on TSan coverage.
- Boost is a large dependency for one baseline. Decide whether to fetch only Boost.Lockfree and
  its headers or require a system Boost.

### v0.2 Hyperliquid JSON parser

**Goal.** A parser specialized for the fixed shapes of Hyperliquid websocket market data messages
that is correct on synthetic fixtures and on locally captured real traffic, and measurably
faster than a general-purpose parser on the same input, or a published explanation of why it is
not.

#### Deliverables

- [x] Synthetic fixtures for `l2Book`, `trades`, and `bbo` channel messages, written from the
      documented shapes (verified 2026-12-13 in the Hyperliquid docs: endpoint
      `wss://api.hyperliquid.xyz/ws`; `l2Book` returns `WsBook`, `trades` returns `WsTrade[]`,
      `bbo` returns `WsBbo`; prices and sizes are decimal strings). These are the only committed
      fixtures. See the data fixtures policy.
- [x] Capture script that records real messages to a git-ignored local directory, for local
      benchmarking only. Captured data is never committed.
- [x] Parser producing typed structs with fixed-point prices and sizes, no allocation on the
      hot path.
- [x] Differential test: every fixture parsed by lobwire and by simdjson yields identical
      structs.
- [x] Fuzz target (libFuzzer) on the parser entry point.
- [x] Benchmarks against simdjson (On Demand API) on synthetic fixtures (CI-reproducible) and on
      locally captured real messages (published numbers state which input was used).
- [x] Write-up with results.

#### Acceptance criteria

- Differential test passes on all committed fixtures; fuzzing runs for a documented time with no
  crashes or sanitizer reports.
- Benchmarks report throughput (bytes/s and messages/s) and per-message latency percentiles
  versus simdjson on documented hardware.
- Malformed or unexpected-shape input is rejected, never misparsed (tested).

#### Baselines

simdjson On Demand, pinned to an exact release tag (to verify current tag when added).

#### Out of scope

Websocket framing, TLS, connection management, and generic JSON support.

#### Risks and open questions

- Hyperliquid can change message shapes without versioning; the parser must detect and reject
  unknown shapes. How often shapes change is unknown.
- Decimal string to fixed-point conversion needs a documented precision and rounding rule per
  asset.
- The docs also list an `l2` diff subscription. Decided 2026-12-14: not in v0.2. Verified that
  day in the docs: the first message is a `WsBook` snapshot, then `WsL2Diff` messages with
  removed-level indexes `r` and changed levels `l` (`p`, `s`, no order count), sent either as
  JSON under `u` or base64 raw-DEFLATE under `c`. The `c` form needs a decompressor, which is
  not a fixed-shape JSON parser, and applying diffs needs a book, which is v0.5. Revisit there.
- simdjson is very fast on general JSON; a specialized parser may win only on small messages.
  That outcome is publishable.

### v0.3 Binance spot SBE decoder

**Goal.** A hand-written decoder for Binance spot SBE market data streams that is correct
against the official schema and compared against code generated by Real Logic's sbe-tool.

Verified 2026-12-14 in binance-spot-api-docs: endpoint `stream-sbe.binance.com:9443`; schema
`sbe/schemas/stream_1_0.xml` (id 1, version 0), last changed in commit `bed5d35`; streams
`<symbol>@trade`, `<symbol>@bestBidAsk`, `<symbol>@depth`, `<symbol>@depth20`; an Ed25519 API
key is required even for public market data. Design: `docs/BINANCE_SBE.md`.

**Data decision (2026-12-14): synthetic fixtures only.** No API key and no recordings. Every v0.3
result states that it was measured on synthetic frames whose size mix is assumed.

#### Deliverables

- [x] Schema fetched at build time from the pinned commit with a SHA-256 check; not committed
      (the source repository has no license file). `cmake/BinanceSbeTool.cmake`.
- [x] Synthetic binary fixtures for each message type, encoded by a generator in the repository
      written from the schema (`scripts/gen-binance-fixtures.py`, `fixtures/binance/`).
- [x] Hand-written decoder for all four events: `TradesStreamEvent`, `BestBidAskStreamEvent`,
      `DepthSnapshotStreamEvent`, `DepthDiffStreamEvent`.
- [x] sbe-tool generated C++ for the same schema (pinned sbe-tool release, verified 2026-12-14:
      `uk.co.real-logic:sbe-all` 1.42.1), generated at build time.
- [x] Differential test: both decoders agree on every fixture and on 120,000 mutants.
- [x] Fuzz target, both directions of acceptance checked.
- [x] Throughput benchmark, latency harness, and bare-metal script (`bench/binance/`,
      `scripts/binance-bench-box.sh`); callgrind profile on the container.
- [x] Bare-metal results and write-up: [docs/v0.3-results.md](docs/v0.3-results.md).

#### Acceptance criteria

- Differential test passes on all fixtures; fuzzing clean under ASan+UBSan.
- Schema id and version are checked on every message; mismatches are rejected (tested).
- Per-message decode latency percentiles and throughput reported versus sbe-tool output on
  documented hardware.

#### Baselines

Real Logic sbe-tool generated C++ (github.com/real-logic/simple-binary-encoding), pinned
release.

#### Out of scope

Binance JSON streams, FIX SBE, user data streams, order entry, a live websocket client, and
recorded data (see the data decision above).

#### Risks and open questions

- Schema evolution: a new stream schema version would appear on the wire without negotiation.
  Decided: reject any version other than 0 (fail closed); see `docs/BINANCE_SBE.md`.
- sbe-tool generated code is already close to optimal; a hand-written decoder may tie. That is
  a valid, publishable result.
- Diff depth update speed has changed several times in 2025 and 2026 (20 ms to 10 ms on
  2026-12-15 per the changelog). Benchmarks decode stored frames offline and do not
  depend on it.
- Synthetic size mix may not match the live feed, so throughput on the mix is indicative;
  per-message-type numbers are the ones to compare.

### v0.4 Nasdaq ITCH 5.0 replay parser

**Goal.** Parse and replay Nasdaq TotalView-ITCH 5.0 files with measured per-message cost, checked
against an independent parser. No Nasdaq data, including Nasdaq's public sample files, is ever
committed to or redistributed from this repository.

**Scope decision (2026-12-14).** Book building moved to v0.5. The project scope in `CLAUDE.md`
defines stage 4 as a replay parser, and a book is the stage 5 pipeline's job; the book-state and
book-update criteria that were listed here are now under v0.5. Design: `docs/ITCH.md`.

Verified 2026-12-14: the spec's latest revision is April 28, 2023 (adds the `O` message); historical
files use BinaryFILE 1.00 framing (u16 big-endian length, zero length ends the session).

#### Deliverables

- [x] Parser for all 23 message types and a BinaryFILE replay loop, header-only, no allocation
      (`include/lobwire/itch/itch.hpp`).
- [x] Synthetic fixture generator written from the spec (`scripts/gen-itch-fixtures.py`,
      `fixtures/itch/`).
- [x] Unit and allocation tests.
- [x] Differential test and fuzz target against bbalouki/itchcpp `v1.6.4` (see `docs/ITCH.md` for
      why this baseline).
- [x] Fetch script for a user-chosen Nasdaq sample file into a git-ignored directory
      (`scripts/fetch-itch-sample.sh`) and a field-by-field check tool (`lobwire_itch_check`).
- [x] Throughput benchmark and per-message latency harness (`bench/itch/`), bare-metal script
      (`scripts/itch-bench-box.sh`).
- [x] Bare-metal results, 2026-12-15 (`results/2026-12-15-v04-itch/`): sample check PASS on
      both machines; throughput and latency for both builds on fixtures, synthetic and sample
      corpora; x86 perf counters.
- [x] Write-up with results: `docs/v0.4-results.md`. lobwire wins on Graviton4 and loses on
      Sapphire Rapids (sample file: 0.82x to 0.93x); the Add Order side check's mispredicted
      branch was the main cause: after the branchless check (PR 72), c7i synthetic is All 1.01x,
      Book 1.05x the overlay (2026-12-16; sample file and ARM not re-measured).
      The All workload's struct copy, not the parser, caused the per-type `A` loss (0.54x to
      about 0.88x without it, container check); harness fixed, per-type hardware rows not rerun.

#### Acceptance criteria

- All ITCH 5.0 message types defined in the spec are parsed; unknown types are counted and
  skipped.
- Tests and CI use only synthetic ITCH messages produced by a generator in the repository,
  written from the spec. No real Nasdaq bytes are committed, not even small slices.
- A fetch script downloads a Nasdaq sample file chosen by the user to a git-ignored directory.
  The script is committed; the downloaded data never enters git history. The script prints
  where the data comes from and that its use is governed by Nasdaq's terms.
- lobwire and the reference parser agree on every message of a user-downloaded sample file.
  This check runs locally, not in CI.
- Parse latency percentiles and messages/s reported on documented hardware. Published results
  name the sample file and date but contain no message content.
- The ITCH 5.0 specification is linked, never copied into the repository.

#### Open questions

- Sample files are published at emi.nasdaq.com/ITCH/Nasdaq ITCH/ (verified 2026-12-13). Terms
  for using them in published benchmarks (not redistribution, which is ruled out) are to verify.
- Whether published statistics derived from sample files (message counts by type) are
  acceptable to Nasdaq (to verify; default is to publish timing only).

### v0.5 End-to-end wire-to-book pipeline

**Goal.** Socket to parser to ring to book in one process, with per-stage latency measured on the
same clock.

Plan (2026-12-16): ITCH only; full-market book first, then UDP replay into a fused and a split
(SPSC ring) pipeline, stamped on one clock from the intended send time. Book design:
[docs/ITCH_BOOK.md](docs/ITCH_BOOK.md).

#### Deliverables

- [x] Step 1: book core (`include/lobwire/itch/book.hpp`), reference model, per-message state tests on
      fixtures, random stream with every error path, no-allocation test.
- [x] Step 2: book differential on mutated streams and a fuzz target with book invariants.
- [x] Step 3: book benchmark versus itchcpp `BookManager`; local sample-file final-book check
  (`lobwire_itch_book_check`); level order moved from a linked list to sorted arrays on measurement.
- [x] Step 4: UDP replay sender (timetable, intended send time in each datagram) and receiver
  (`include/lobwire/feed/`, `docs/FEED.md`); gaps end the run.
- [x] Step 5: pipeline harness, fused and split, per-stage HdrHistogram, rate sweep and file-clock
  replay (`lobwire_itch_pipeline`, `scripts/pipeline-bench-box.sh`, `docs/PIPELINE.md`).
- [x] Step 6: bare-metal run and write-up ([docs/v0.5-results.md](docs/v0.5-results.md)): fused wins;
      c8g keeps up with the sample at 10x, c7i tips over between 3x and 10x.

#### Acceptance criteria

- ITCH book (moved from v0.4): book state after replaying a user-downloaded sample file matches
  an independent reference (method to decide; candidates: bbalouki/itchcpp's book engine,
  charles-cooper/itch-order-book). This check runs locally, not in CI. Book-update latency
  percentiles reported on documented hardware.

- Per-stage and end-to-end latency percentiles (p50/p99/p99.9/max) reported on documented
  hardware, measured with timestamps from a single clock domain.
- Replay mode (from synthetic fixtures in CI, user-downloaded or locally captured data
  elsewhere) is deterministic and produces the same book as the standalone v0.2 to v0.4
  components.
- Live mode is never used in tests.
- No allocation on the hot path, verified by test.

#### Open questions

- Where to timestamp ingress: kernel receive timestamps (`SO_TIMESTAMPING`) versus user space
  after `recv`. Kernel bypass is out of scope, so the floor is the kernel stack.
- Which feed drives the live demo, given network distance to the exchange dominates.
- One thread per stage versus fused stages; must be decided by measurement.

### v1.0 Stable API, full methodology, results write-up

**Goal.** A stable, documented public API, a complete methodology document, and a single
results write-up covering every release.

#### Acceptance criteria

- Public headers documented; API changes after v1.0 follow semantic versioning.
- `docs/METHODOLOGY.md` covers every harness in the repository.
- Results reproducible by a third party from the repository and documented hardware.
- All prior release criteria still pass in CI.

#### Open questions

- Which hardware to standardize on for the final results.
- Whether to revisit any non-goal (see below).

## Cross-cutting tracks

### Benchmarking methodology (`docs/METHODOLOGY.md`)

Created at v0.1, extended each release. Covers clocks and calibration, core pinning and host
tuning, warmup, coordinated omission, run counts and how variance is reported, histogram
configuration, and the required machine block for every result.

### Hardware matrix

| Role | Platform | Valid for |
|------|----------|-----------|
| ARM memory-ordering tests | Apple Silicon (macOS) | Correctness and stress; latency indicative only (no pinning, to verify) |
| Latency and throughput | Dedicated-CPU x86-64 Linux (bare metal or dedicated host) | All performance claims |
| ARM latency (optional) | Linux on ARM bare metal | ARM performance claims |
| CI | GitHub-hosted `ubuntu-latest` | Build, tests, sanitizers only |

Shared-vCPU machines, including GitHub-hosted runners and ordinary cloud VMs, are not valid for
latency claims and their numbers are never published as results.

### CI and sanitizers

GitHub Actions on every push and pull request: GCC and Clang, each in Release, ASan+UBSan, and
TSan. Tests run in every job. Benchmarks are built but not run in CI. Warnings are errors.

### Email guard

The `email-guard` CI job fails if any commit in a pull request (or in a push range) has an author
or committer email that does not end in `@users.noreply.github.com`, or if any tracked file
contains an email address that is not a GitHub noreply address. All other CI jobs depend on it.
Offending addresses are not printed in logs.

### Data fixtures

Rules, in force from v0.2 onward:

1. **No licensed exchange data is committed or redistributed.** This covers Nasdaq ITCH in
   particular, including Nasdaq's public sample files and any slice of them.
2. **Fixtures for licensed feeds are synthetic.** They are produced by generators in the
   repository, written from the public spec, and committed under `fixtures/` with a README that
   names the generator and the spec revision.
3. **Real data is fetched by the user.** A fetch script downloads it to a git-ignored directory.
   Downloaded data never enters git history and is never uploaded as a CI artifact.
4. **Specs are linked, never copied.** No exchange PDF or other spec document is committed.
5. **Binance and Hyperliquid fixtures stay synthetic or minimal** until each venue's API terms
   are reviewed for redistribution of recorded messages and schemas (to verify). Until then,
   real captures stay local, like Nasdaq data.
6. **Tests never connect to live feeds.**

## Non-goals

| Non-goal | Reason | Revisit after v1.0? |
|----------|--------|---------------------|
| Order entry | Market data path only; order entry needs exchange credentials and risk controls | Maybe |
| Trading logic | Not a strategy project; would dilute the measurement focus | No |
| FIX | Session protocol aimed at order entry; the chosen feeds deliver the same market data without it | Maybe |
| CME MDP3 | Realistic use needs licensed data and multicast infrastructure | Maybe |
| MPSC queues | SPSC is sufficient for a single-feed pipeline; MPSC is a different design problem | Maybe |
| Kernel bypass | Requires specific NICs and drivers; the kernel stack is the stated baseline | Maybe |
| Windows | Pinning, clocks, and sanitizers are measured on Linux and macOS only | No |
