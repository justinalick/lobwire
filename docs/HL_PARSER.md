# Hyperliquid websocket parser design (v0.2)

`lobwire::hl::parse_message` (`include/lobwire/hl/messages.hpp`, `src/hl/parser.cpp`) parses
Hyperliquid `l2Book`, `trades`, and `bbo` websocket frames into typed structs with exact
fixed-point prices. This document states each decision, why, and what it costs.

Sources, verified 2026-12-13:

- [HL-SUBS] Hyperliquid docs, Websocket > Subscriptions:
  <https://hyperliquid.gitbook.io/hyperliquid-docs/for-developers/api/websocket/subscriptions>
- [HL-TICK] Hyperliquid docs, Tick and lot size:
  <https://hyperliquid.gitbook.io/hyperliquid-docs/for-developers/api/tick-and-lot-size>
- [OBS] `hyperliquid-dex/order_book_server`, `server/src/types/mod.rs` and
  `server/src/types/subscription.rs` at commit 8b4f237 (2026-07-15).

## Scope

Three channels: `l2Book` (`WsBook`), `trades` (`WsTrade[]`), `bbo` (`WsBbo`). Any other channel,
including `subscriptionResponse` and `pong`, returns `kUnsupportedChannel` after reading only the
channel name, so the caller can skip it cheaply. Not covered: websocket framing, TLS, the `l2`
diff subscription, generic JSON.

## Prices and sizes are exact integers

[HL-TICK]: sizes have at most `szDecimals` decimals; prices at most `6 - szDecimals` (perps) or
`8 - szDecimals` (spot). So every valid value is an integer in units of `10^-decimals`, and lobwire
stores it as one (`int64_t` price, `uint64_t` size). No `double` is ever produced.

**Excess decimals are rejected, not rounded** (rule taken from justinalick/hyperghost). A rounded
price is a price the exchange never quoted; a rejection surfaces a wrong scale table or a feed
change immediately. Trailing zeros are not significant, so `97105.00` at one decimal is accepted
as `971050`.

The 5-significant-figure rule is not enforced. It is an order-entry validity rule, integer prices
are exempt from it, and an aggregated book (`nSigFigs`) changes it. A price that violates it is a
feed anomaly to measure, not a parse error.

Scales come from a `CoinTable` filled at startup from the info endpoint's `meta` response.
An unknown coin is `kUnknownCoin`.

## Keys in any order, but exactly the expected keys

The docs list `WsBook` as `coin, levels, time` and `WsTrade` with `hash` before `time` [HL-SUBS].
The open-source server declares `coin, time, levels` and its own example trade has `time` before
`hash` [OBS]. Field order is therefore not a contract, and a parser that assumed it would break on
a harmless reordering. Each object is parsed by reading a key, dispatching on it, and parsing the
value with a typed routine; a bitmask records the keys seen.

- Missing, duplicate, or unknown key: `kShape`. Unknown keys are rejected rather than skipped
  because a new field (for example a flag that changes what `sz` means) would otherwise be
  silently ignored. Cost: a harmless field addition by the exchange stops the parser until the
  code is updated. That is the intended failure mode for a market data path.
- Because `coin` can come after `px` and `sz`, prices and sizes are held as string views into the
  input and converted when the object closes. The views live on the stack (at most 40 per book).
- The envelope is the exception: `channel` must be its first key, so the payload type is known
  before `data` is parsed. Every observed source sends it first. If that ever changes, frames are
  rejected as `kShape`, not misparsed.

## Other strictness

- JSON whitespace between tokens is accepted (cheap, and the server could pretty-print).
- String escapes are rejected (`kShape`). No field in these messages needs one, and rejecting them
  keeps every string a view into the input with no copy.
- Integers (`time`, `tid`, `n`) must be non-negative JSON integers; a fraction or exponent is
  `kShape`, a leading zero is `kSyntax`, a value that does not fit is `kOverflow`.
- `hash` must be `0x` plus 64 hex digits and each user `0x` plus 40; they are decoded to bytes.
- At most 20 levels per book side (`kTooManyLevels`); the trade count is bounded by the caller's
  buffer (`kTooManyTrades`). Nothing is truncated.
- The parser reads only inside the given `string_view` and needs no padding. Every prefix of a
  fixture frame is tested to be rejected, under ASan in CI.

## Hot path

`parse_message` allocates nothing, throws nothing, and takes no locks. The output `Message` and
the trade buffer are owned by the caller and reused. `tests/hl_parser_alloc_test.cpp` replaces the
global `operator new` and checks that parsing every fixture, plus rejected frames, calls it zero
times.

## Testing

- `fixtures/hyperliquid/expected.txt`: the generator computes every price, size, and id as an
  integer first and formats strings from it, so the fixture test checks the parser against an
  oracle that involves no JSON parser.
- Hand-written frames cover each rejection rule (`tests/hl_parser_test.cpp`).
- Differential test (`tests/hl_differential_test.cpp`): every fixture parsed by lobwire and by
  the simdjson On Demand reference (`reference/hl_simdjson.cpp`, simdjson v5.4.1) gives identical
  structs, and both reject each shape violation.
- Fuzzing (`fuzz/hl_parse_fuzz.cpp`, libFuzzer, ASan+UBSan): no crash or overread, an accepted
  input is fully consumed, and any input lobwire accepts is also accepted by the reference with
  identical output. lobwire is the stricter parser (it rejects escapes), so the converse is not
  checked. CI runs it for 60 s on every push.
- Correction, 2026-12-14: until then the fuzz build instrumented only the harness for coverage,
  not the parser library, so libFuzzer saw about 35 edges and mutated nearly blind. The 2026-12-13
  local run (9.4 million executions in 90 s, no findings) therefore says little. Fixed by building
  every target with `-fsanitize=fuzzer-no-link` under `LOBWIRE_FUZZ`. The same 20 s run now reaches
  799 edges instead of 35. Coverage-guided rerun on 2026-12-14 (Clang 18, ASan+UBSan, shared-vCPU
  container): 41.3 million executions in 600 s, 828 edges, no findings.

## Baseline

`reference/hl_simdjson.cpp` implements the same contract with simdjson On Demand: same structs,
same key rules, same `parse_decimal`. The benchmark therefore compares JSON handling, not
different amounts of validation. A simdjson parser that skipped unknown keys or ignored key
order would be faster and would also accept frames lobwire rejects; that is not the comparison.

simdjson selects its On Demand kernel at compile time. Without `-march` flags on x86-64 the
kernel is `fallback` (no SIMD); with `LOBWIRE_NATIVE=ON` on an Ice Lake host it is `icelake`.
The benchmark prints the kernel in its context block, and published results must state it.

## Profile-driven changes

The first version lost to the simdjson reference on throughput (shared-vCPU signal, not a
result). Each change below was made only after a callgrind profile pointed at it. Instruction
counts are deterministic, so they are usable on a shared machine where wall time is not; they
are not latency claims. Counts are instructions per frame on the synthetic corpus, GCC 13, `-O2 -g`.

| Change | lobwire | simdjson reference |
|--------|---------|--------------------|
| Baseline (PR 42) | 23,697 | 18,384 |
| Whitespace skip: one compare when the next byte is not whitespace (compact frames never have any) | 22,658 | 18,384 |
| String scan: one 256-entry table load per byte instead of three compares | 21,217 | 18,384 |
| Hex: shared table decoder (`hex.hpp`, used by both parsers); lobwire decodes fixed-length hashes and addresses in the same pass that finds the closing quote | 15,679 | 16,557 |

After these, per channel: l2Book 40,149 vs 40,660, trades 23,169 vs 24,728, bbo 3,329 vs 3,600.
Fewer instructions is not the same as less time: on the shared container lobwire leads on trades
and is still slightly behind on l2Book in wall time. Only a pinned run on qualified hardware
decides.

The hex decoder is shared on purpose. A faster decoder in lobwire alone would be a win for hex
decoding, not for the parser design. The fused scan is lobwire's alone because it depends on
knowing the field's exact length, which is the point of a specialized parser.

## Benchmark

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target lobwire_hl_bench
./build/bench/lobwire_hl_bench                                  # synthetic fixtures
LOBWIRE_HL_CORPUS=captures/hyperliquid/<run> ./build/bench/lobwire_hl_bench   # a recording
```

Before timing, every frame is parsed by both parsers and the outputs compared; the run aborts on
any rejection or difference. Frames for other channels (`subscriptionResponse`, `pong`) are
dropped. `channel:0` is all frames, `1` l2Book, `2` trades, `3` bbo. One iteration parses each
selected frame once; `bytes_per_second` counts frame bytes.

### Per-message latency

`lobwire_hl_latency` times one parse call per frame with the fenced cycle counter from
`bench/latency/clock.hpp` and records every sample in HdrHistogram (1 ns to 10 s, 3 significant
digits). Each frame is parsed by both parsers back to back, and the one that goes first alternates
by pass. One warmup pass is discarded, the counter's own overhead is printed (not subtracted), and
p50, p99, p99.9, p99.99, and max are reported per channel.

```sh
LOBWIRE_HL_CORPUS=captures/hyperliquid/<run> ./build/bench/lobwire_hl_latency --cpu 2 --passes 50 --out <dir>
```

It refuses to run unpinned, under a hypervisor flag, or without an invariant counter unless `--dev`
is given, and then prints NOT PUBLISHABLE.

**Coordinated omission.** This is the service time of a synchronous call in a closed loop with
no arrival schedule and no queue, so the loop hides no waiting time, and every sample, including
stalls, is kept. Queueing under real arrival rates is a pipeline property, measured in v0.5, where
the per-frame receive times from `hl-record.py` (`recv_ns.txt`) can drive an open-loop replay.

Results on bare metal (x86 and ARM, recording and synthetic corpora): [v0.2-results.md](v0.2-results.md).
