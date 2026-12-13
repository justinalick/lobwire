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

**Excess decimals are rejected, not rounded** (rule taken from justinalick/hl-replay). A rounded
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
- Planned: a differential test against simdjson On Demand, a libFuzzer target, and benchmarks.
