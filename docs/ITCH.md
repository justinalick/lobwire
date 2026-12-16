# Nasdaq ITCH 5.0 parser design (v0.4)

`lobwire::itch` (`include/lobwire/itch/itch.hpp`) decodes Nasdaq TotalView-ITCH 5.0 messages into
typed structs and replays BinaryFILE files, the format of Nasdaq's historical ITCH files. It does
not build a book; that is v0.5.

## Sources (verified 2026-12-14)

- [Nasdaq TotalView-ITCH 5.0 specification](https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf).
  The latest entry in its revision log (Appendix A) is April 28, 2023, which added the Direct
  Listing with Capital Raise message (`O`) and Imbalance Direction `P` (Paused). The protocol
  version stayed 5.0.
- [BinaryFILE 1.00](https://www.nasdaqtrader.com/content/technicalSupport/specifications/dataproducts/binaryfile.pdf):
  each message is preceded by a 2-byte big-endian payload length; a zero-length message marks the
  end of the session, and a file without one may be incomplete. No maximum length is defined.

Both are linked, never copied (ROADMAP.md, data fixtures). Field offsets are written in the
header with a comment per field.

## Scope

All 23 message types in the spec, each with one fixed length:

| Type | Message | Length | | Type | Message | Length |
|------|---------|-------:|-|------|---------|-------:|
| `S` | System Event | 12 | | `E` | Order Executed | 31 |
| `R` | Stock Directory | 39 | | `C` | Order Executed With Price | 36 |
| `H` | Stock Trading Action | 25 | | `X` | Order Cancel | 23 |
| `Y` | Reg SHO Restriction | 20 | | `D` | Order Delete | 19 |
| `L` | Market Participant Position | 26 | | `U` | Order Replace | 35 |
| `V` | MWCB Decline Level | 35 | | `P` | Trade (non-cross) | 44 |
| `W` | MWCB Status | 12 | | `Q` | Cross Trade | 40 |
| `K` | IPO Quoting Period Update | 28 | | `B` | Broken Trade | 19 |
| `J` | LULD Auction Collar | 35 | | `I` | NOII | 50 |
| `h` | Operational Halt | 21 | | `N` | RPII | 20 |
| `A` | Add Order | 36 | | `O` | DLCR Price Discovery | 48 |
| `F` | Add Order with MPID | 40 | | | | |

Not in scope: SoupBinTCP and MoldUDP64 session layers (live transport; the replay reads files),
GLIMPSE snapshots, and the book (v0.5).

## API

```cpp
template <class Handler> Error decode(std::span<const std::byte> msg, Handler&& h) noexcept;
template <class Handler> ReplayResult replay(std::span<const std::byte> file, Handler&& h) noexcept;
```

`decode` reads one message and calls `h(const T&)` with the struct for its type. `replay` walks a
whole BinaryFILE held in memory. Both are header-only templates so the handler call inlines into
the type switch; a callback through `std::function` or a virtual call would put an indirect call
on every message. The caller's handler must accept all 23 structs (a generic lambda does).

The structs hold fields in wire order with native integer types. Alpha fields are raw byte arrays,
padding included: trimming is work the hot path does not need, and a symbol compares faster as 8
fixed bytes than as a trimmed string.

## Validation policy

| Check | On failure | Why |
|-------|------------|-----|
| Length equals the spec's fixed length for the type | `kLengthMismatch`; replay stops | ITCH has no block-length or version field. A known type with another length means the file or the parser is wrong; skipping it could silently desynchronize a book. |
| Type byte is a known type | `kUnknownType`; replay counts it and skips by the length prefix | Nasdaq added `O` in 2023 without a version change. A future type must not stop a replay, and the length prefix makes skipping safe. |
| Add Order side is `B` or `S` | `kBadSide`; replay stops | A book cannot apply an order without a side. |
| Any other code field (event code, trading state, cross type, imbalance direction, ...) | Not checked; passed through | Nasdaq extends these value lists within 5.0 (Imbalance Direction `P`, 2023; Cross Type `A`, 2022). Rejecting an unlisted value would turn a harmless spec update into an outage, and the parser cannot act on these values anyway. |
| Bytes after the end-of-session marker | `kTrailingBytes` | The marker ends the session by definition. |
| File ends inside a length prefix or a message | `kTruncated`, offset of the cut message | |

Locate codes, timestamps, and prices are not range-checked: their meaning (a locate with no Stock
Directory entry, a timestamp past midnight) is a book or session question, not a parse error.

This differs from the v0.3 SBE decoder, which rejects an unknown schema version: SBE carries a
version field, so a change is detectable and must be reviewed. ITCH changes arrive as new types
or new code values with no version signal, so the parser fails closed only where it must
(lengths, sides) and passes through the rest.

## Byte order and alignment

Every integer is big-endian. Fields are read with `memcpy` into a native integer and byte-swapped
on little-endian hosts (`__builtin_bswap16/32/64`, GCC and Clang); this compiles to a load plus a
`bswap` or `rev` with no alignment requirement. ITCH messages are packed and most fields are
unaligned, so a cast to a packed struct would be undefined behavior; `memcpy` is not. The u48
timestamp is a u16 load and a u32 load, so no read goes past the field. Tests decode every fixture
at all eight byte offsets.

## Testing

- `fixtures/itch/` is synthetic, produced by `scripts/gen-itch-fixtures.py`: all 23 types, a
  book-consistent order flow, and edge values. The generator is a separate implementation of the
  layout in Python and shares no code or tables with the parser. Its `expected.txt` is written
  from field values before encoding.
- `tests/itch_test.cpp`: every fixture against the oracle; one Add Order laid out by hand from the
  spec's offset table; every type dispatches to its own struct; every non-spec length and every
  unknown type byte; every side byte; unaligned input; every prefix of a BinaryFILE; unknown
  types skipped; trailing bytes after the end marker.
- `tests/itch_alloc_test.cpp`: replaying the fixtures and rejecting malformed input call
  `operator new` zero times.
- Mutation check (manual, 2026-12-14): moving one field offset by a byte fails three tests;
  accepting any side byte fails two.

The generator and the parser were both written from one reading of the spec, so a shared
misreading would pass every test above. The check against that is the differential test against
an independent third-party parser:

- `tests/itch_differential_test.cpp`: itchcpp decodes every fixture to the same fields as lobwire
  (all 23 types). Then 101,312 seeded mutants (type byte, side byte, random bytes, cuts,
  extensions) must agree wherever the two policies agree and show exactly the documented
  difference where they do not (longer than spec, bad side).
- `fuzz/itch_fuzz.cpp` (libFuzzer, ASan+UBSan, coverage-instrumented libraries): the same
  per-message comparison, plus the input replayed as a whole BinaryFILE. CI runs it for 60 s per
  push with a cached corpus. Local run 2026-12-14: 120 s, 29.8 million inputs, 310 edges, no
  findings.

## Baseline and differential reference

[bbalouki/itchcpp](https://github.com/bbalouki/itchcpp), pinned to tag `v1.6.4` (commit
`23f8828`, verified 2026-12-14). Why this one:

- It covers all 23 types including `O` (checked in its source), is MIT licensed, has a tagged
  release history, ships fuzz targets, and its v1.6.4 tag is dated 2026-07-27. Its README also
  reports a vcpkg port and a PyPI package (not verified here). It offers two decoders: an
  eager parser that calls a `std::function` with a `std::variant` of message structs, and a
  zero-copy overlay that converts fields on access. Both are benchmarked; the overlay is the fair
  comparison for a caller that reads few fields.
- One policy difference to handle in the differential test: itchcpp accepts a message longer than
  the spec's length and skips the extra bytes; lobwire rejects it (see the validation policy).
- Alternatives considered and rejected: charles-cooper/itch-order-book (BSD-3, widely cited, but
  parses only the order messages, reads through misaligned pointer casts, and was last changed in
  2022; it is a candidate book baseline for v0.5 instead); several 2025 and 2026 portfolio
  repositories without releases or packaging.

There is no dominant open-source ITCH parser comparable to simdjson for JSON or sbe-tool for SBE.
A win against itchcpp says lobwire beats one maintained library, not the state of the art; the
write-up will say so.

## Benchmarks

Bare-metal results (2026-12-15): [v0.4-results.md](v0.4-results.md). On the sample file lobwire
wins on Graviton4 (All 1.15x to 1.36x) and loses on Sapphire Rapids (0.82x to 0.93x), mostly
because the Add Order side check compiled to a mispredicted branch. With the branchless check
(PR 72) c7i reaches All 1.01x and Book 1.05x the overlay on the synthetic corpus (2026-12-16).

- `bench/itch/itch_bench.cpp` (Google Benchmark): whole-corpus replay, lobwire versus itchcpp's
  eager parser and its zero-copy overlay. Two workloads, because a handler that is inlined lets
  the compiler drop fields it never reads:
  - **All**: every field of every message is materialized: the handler's argument escapes
    (address made observable, memory clobbered), with no copy. Measures decoding. Until
    2026-12-16 it copied the message first, which distorted per-type ratios through failed
    store forwarding ([Finding 6](v0.4-results.md#finding-6)).
  - **Book**: only what a book needs (order refs, side, shares, price of A, F, E, C, X, D, U).
    Measures what v0.5 will pay. The overlay runs here only.
  Per-type rows run All on a corpus holding one message type.
- `bench/itch/itch_latency.cpp`: one length-prefixed message per sample, both parsers back to
  back, alternating order, HdrHistogram, counter overhead printed. A parse costs less than one
  counter read, so these percentiles are mostly the counter; throughput is the cost number.
- `bench/itch/itch_check.cpp`: field-by-field lobwire versus itchcpp over a whole file, for real
  sample files. Prints counts only.
- `scripts/itch-bench-box.sh`: the bare-metal procedure (fixtures, a 5-million-message synthetic
  corpus larger than any LLC, and optionally the first 1 GiB of a Nasdaq sample file after the
  check passes).

Container profile (callgrind instructions per message, deterministic; not a performance claim,
2026-12-14, GCC 13 `-O3`, fixtures mix): All 87.8 lobwire versus 95.4 itchcpp; Book 46.3 lobwire
versus 55.1 overlay and 93.1 eager. On the All workload the two are close: decoding every field
costs about the same however it is dispatched. The difference is in Book, where lobwire's inlined
handler lets unread fields go undecoded and avoids a `std::function` call per message.

## Real data

Nasdaq publishes sample BinaryFILE files at
[emi.nasdaq.com/ITCH/Nasdaq ITCH/](https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/) (listing verified
2026-12-14; `MMDDYYYY.NASDAQ_ITCH50.gz` files are 3.5 to 5.6 GB compressed). They are never
committed or redistributed here. `scripts/fetch-itch-sample.sh FILE [--head-bytes N]` downloads
a file the user picks into `data/itch/` (git-ignored), prints that Nasdaq's terms govern it, and
can stream-decompress only a prefix so the whole file is not needed. Published results name the
file and the prefix size and contain timings and a pass or fail, never message content or
counts.
