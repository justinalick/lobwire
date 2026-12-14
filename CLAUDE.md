# lobwire

Public C++20 repo: github.com/justinalick/lobwire. A wire-to-book market data path: socket, parser, lock-free ring, order book, with published latency benchmarks. Purpose: a portfolio project that survives questioning from HFT low-latency engineers. Correctness first, then measurement, then speed.

## Scope (strict order; do not start a stage until the previous one ships)
1. v0.1 SPSC ring buffer: acquire/release ordering, cache-line padding (hardcoded per architecture and commented: 64 bytes, 128 on x86-64 since v0.1.1 on measurement), cached head/tail indices, power-of-two capacity. TSan-clean. Stress tests on x86 and ARM (Graviton bare metal; Apple Silicon optional). Ping-pong latency harness with pinned cores and HdrHistogram. Baselines: rigtorp SPSCQueue, Boost.Lockfree spsc_queue. Write-up with results.
2. Hyperliquid websocket JSON parser specialized for fixed message shapes, benchmarked against simdjson on recorded real messages.
3. Binance spot SBE market data decoder, benchmarked against Real Logic sbe-tool generated C++.
4. Nasdaq ITCH 5.0 replay parser on sample files.
5. End-to-end pipeline with per-stage latency.
Out of scope until stage 5 ships: FIX, CME MDP3, MPSC, kernel bypass, order entry, trading logic.

## Engineering standards
- C++20, CMake, builds clean under GCC and Clang with -Wall -Wextra -Werror.
- CI (GitHub Actions): Release, ASan+UBSan, and TSan builds; tests run on every push.
- No heap allocation, exceptions, or locks on the hot path. Say so explicitly when code is hot path.
- Tests: GoogleTest or Catch2. Property/stress tests for the queue.
- Throughput: Google Benchmark. Latency: custom harness, report p50/p99/p99.9/max, never averages alone.
- Every benchmark result records CPU model, core pinning, compiler and flags, OS, and run count. Shared-vCPU cloud machines are not valid for latency claims.
- A comparison holds only within one run on one machine. Every A/B reruns its baseline in the same session, interleaved.
- Address coordinated omission explicitly in the methodology.
- Losing or null results get published with an explanation, not hidden.

## How to work with me
- Be blunt. Challenge scope creep, premature micro-optimization, and any claim not backed by a measurement.
- Flag correctness and UB issues before performance issues.
- For every atomic, state the memory order and why it is sufficient, so I can defend each line in an interview.
- When I propose something, give the strongest objection before agreeing.
- Prefer small, reviewable diffs. Show the test that proves a change.
- When citing a library, API, or exchange spec, verify against current docs; say when unverified.

## Writing
- US English. No em dashes in READMEs, docs, or write-ups.
- Commit messages: imperative, short subject, body explains why.

## Privacy
- Never put my personal email in commits, docs, or examples. Use my GitHub noreply address.
- No material from client, employer, or NDA work.
