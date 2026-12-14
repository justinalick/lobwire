#!/usr/bin/env python3
"""Generate synthetic Binance spot SBE market data fixtures for lobwire v0.3.

Every value is made up: prices follow a seeded random walk, ids and
timestamps are synthetic. Nothing here comes from a recording.

The byte layout is written by hand from the Binance spot SBE stream schema
stream_1_0.xml (schema id 1, version 0), as published in
github.com/binance/binance-spot-api-docs, sbe/schemas/stream_1_0.xml, last
changed in commit bed5d35 (verified 2026-12-14). The schema itself is not
committed (see ROADMAP.md, data fixtures). This encoder deliberately does not
read the XML or use sbe-tool: it is a third, independent implementation of the
layout, so a mistake shared by the hand-written decoder and the sbe-tool
reference would still have to be repeated here to go unnoticed.

Layout summary (little-endian, no padding; SBE 1.0):
  messageHeader       blockLength u16, templateId u16, schemaId u16, version u16
  groupSizeEncoding   blockLength u16, numInGroup u32   (trades)
  groupSize16Encoding blockLength u16, numInGroup u16   (bids, asks)
  varString8          length u8, then that many UTF-8 bytes (symbol, last)

  10000 TradesStreamEvent        root 18: eventTime i64, transactTime i64,
                                 priceExponent i8, qtyExponent i8
                                 trades entry 25: id i64, price i64, qty i64,
                                 isBuyerMaker u8 (isBestMatch is constant,
                                 not on the wire)
  10001 BestBidAskStreamEvent    root 50: eventTime, bookUpdateId i64,
                                 priceExponent, qtyExponent, bidPrice,
                                 bidQty, askPrice, askQty (i64 each)
  10002 DepthSnapshotStreamEvent root 18: eventTime, bookUpdateId,
                                 priceExponent, qtyExponent; bids, asks
                                 entries 16: price i64, qty i64
  10003 DepthDiffStreamEvent     root 26: eventTime, firstBookUpdateId,
                                 lastBookUpdateId, priceExponent,
                                 qtyExponent; bids, asks as above

Outputs, in fixtures/binance/:
  frames.hex    one SBE message (one websocket binary frame) per line, hex
  expected.txt  the exact integers each frame must decode to, one line per
                frame, computed before encoding so the oracle does not depend
                on any decoder (format in expected_line)

The output is deterministic for a given --seed. Rerun after changing this
script and commit the result:
  python3 scripts/gen-binance-fixtures.py
"""

import argparse
import os
import random
import struct

SCHEMA_ID = 1
SCHEMA_VERSION = 0

TRADES, BBO, DEPTH20, DEPTH = 10000, 10001, 10002, 10003
ROOT_LEN = {TRADES: 18, BBO: 50, DEPTH20: 18, DEPTH: 26}
TRADE_ENTRY_LEN = 25
LEVEL_ENTRY_LEN = 16

# symbol, start price, price exponent, qty exponent, typical qty (units).
# Exponents are per message in the schema; real values per symbol are
# unverified (a recording will tell), so the fixtures exercise a spread of
# them, including qtyExponent 0 and the non-ASCII symbol case the docs call
# out ("symbol names containing non-ASCII characters ... encoded in UTF-8").
SYMBOLS = [
    ("BTCUSDT", 97000.0, -2, -5, 2000),
    ("ETHUSDT", 3600.0, -2, -4, 5000),
    ("SOLUSDT", 190.0, -2, -3, 20000),
    ("PEPEUSDT", 0.0000185, -8, 0, 5_000_000),
    ("币安人生USDT", 0.1234, -4, 0, 1000),
]

T0_US = 1_797_206_400_000_000  # 2026-12-14 00:00:00 UTC, synthetic


def header(template, block_len=None):
    return struct.pack("<HHHH", ROOT_LEN[template] if block_len is None else block_len,
                       template, SCHEMA_ID, SCHEMA_VERSION)


def var_string8(s):
    b = s.encode("utf-8")
    assert 0 < len(b) < 256
    return struct.pack("<B", len(b)) + b


def levels_group(levels):
    out = struct.pack("<HH", LEVEL_ENTRY_LEN, len(levels))
    for px, qty in levels:
        out += struct.pack("<qq", px, qty)
    return out


class Walk:
    """Per-symbol state: mid price in exponent units, ids, clock."""

    def __init__(self, rng, sym, start, pexp, qexp, qty):
        self.rng = rng
        self.sym = sym
        self.pexp = pexp
        self.qexp = qexp
        self.qty = qty
        self.mid = max(10, int(round(start * 10 ** (-pexp))))
        self.tick = max(1, self.mid // 100_000)
        self.trade_id = rng.randrange(1, 5_000_000_000)
        self.update_id = rng.randrange(10_000_000_000, 80_000_000_000)

    def step(self):
        self.mid = max(10 * self.tick, self.mid + self.rng.randint(-3, 3) * self.tick)

    def q(self):
        return max(1, int(self.rng.expovariate(1.0 / self.qty)))

    def side(self, sign, count, start_off=1):
        return [(self.mid + sign * (start_off + i) * self.tick, self.q()) for i in range(count)]


def expected_levels(levels):
    return [str(len(levels))] + [f"{p} {q}" for p, q in levels]


def make_trades(w, t):
    n = min(64, max(1, int(w.rng.expovariate(1 / 2.5))))
    trades = []
    for _ in range(n):
        w.trade_id += 1
        px = w.mid + w.rng.randint(-2, 2) * w.tick
        trades.append((w.trade_id, px, w.q(), w.rng.random() < 0.5))
    event = t + w.rng.randrange(50, 2000)
    body = struct.pack("<qqbb", event, t, w.pexp, w.qexp)
    body += struct.pack("<HI", TRADE_ENTRY_LEN, n)
    for tid, px, qty, maker in trades:
        body += struct.pack("<qqqB", tid, px, qty, 1 if maker else 0)
    frame = header(TRADES) + body + var_string8(w.sym)
    exp = ["trade", w.sym, str(event), str(t), str(w.pexp), str(w.qexp), str(n)]
    exp += [f"{tid} {px} {qty} {int(m)}" for tid, px, qty, m in trades]
    return frame, " ".join(exp)


def make_bbo(w, t):
    w.update_id += w.rng.randrange(1, 40)
    bid = (w.mid - w.tick, w.q())
    ask = (w.mid + w.tick, w.q())
    body = struct.pack("<qqbbqqqq", t, w.update_id, w.pexp, w.qexp, bid[0], bid[1], ask[0], ask[1])
    frame = header(BBO) + body + var_string8(w.sym)
    exp = ["bbo", w.sym, str(t), str(w.update_id), str(w.pexp), str(w.qexp),
           str(bid[0]), str(bid[1]), str(ask[0]), str(ask[1])]
    return frame, " ".join(exp)


def make_depth20(w, t):
    w.update_id += w.rng.randrange(1, 400)
    bids = w.side(-1, 20)
    asks = w.side(+1, 20)
    body = struct.pack("<qqbb", t, w.update_id, w.pexp, w.qexp)
    body += levels_group(bids) + levels_group(asks)
    frame = header(DEPTH20) + body + var_string8(w.sym)
    exp = ["depth20", w.sym, str(t), str(w.update_id), str(w.pexp), str(w.qexp)]
    exp += expected_levels(bids) + expected_levels(asks)
    return frame, " ".join(exp)


def make_depth(w, t):
    first = w.update_id + 1
    w.update_id += w.rng.randrange(1, 300)

    def count():
        # Mostly small, sometimes empty (one side unchanged), rarely large.
        r = w.rng.random()
        if r < 0.15:
            return 0
        if r < 0.95:
            return w.rng.randint(1, 12)
        return w.rng.randint(13, 250)

    def side(sign, n):
        lv = []
        for _ in range(n):
            px = w.mid + sign * w.rng.randint(1, 400) * w.tick
            qty = 0 if w.rng.random() < 0.3 else w.q()  # qty 0 = level removed
            lv.append((px, qty))
        return lv

    bids = side(-1, count())
    asks = side(+1, count())
    body = struct.pack("<qqqbb", t, first, w.update_id, w.pexp, w.qexp)
    body += levels_group(bids) + levels_group(asks)
    frame = header(DEPTH) + body + var_string8(w.sym)
    exp = ["depth", w.sym, str(t), str(first), str(w.update_id), str(w.pexp), str(w.qexp)]
    exp += expected_levels(bids) + expected_levels(asks)
    return frame, " ".join(exp)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--seed", type=int, default=20261214)
    ap.add_argument("--frames", type=int, default=600)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "fixtures", "binance"))
    args = ap.parse_args()

    rng = random.Random(args.seed)
    walks = [Walk(rng, *s) for s in SYMBOLS]
    # Mix by message count: trades and bbo dominate a live feed; depth20 every
    # 50 ms and diff depth every 10 ms per symbol.
    kinds = [(make_trades, 0.40), (make_bbo, 0.35), (make_depth, 0.17), (make_depth20, 0.08)]
    t = T0_US
    frames, expected = [], []
    for i in range(args.frames):
        w = walks[i % len(walks)] if i < 4 * len(walks) else rng.choice(walks)
        if i < 4 * len(walks):
            make = kinds[i // len(walks)][0]  # every kind for every symbol first
        else:
            make = rng.choices([k for k, _ in kinds], [p for _, p in kinds])[0]
        w.step()
        t += rng.randrange(100, 5000)
        frame, exp = make(w, t)
        frames.append(frame.hex())
        expected.append(exp)

    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, "frames.hex"), "w", encoding="ascii") as f:
        f.write("\n".join(frames) + "\n")
    with open(os.path.join(args.out, "expected.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(expected) + "\n")


if __name__ == "__main__":
    main()
