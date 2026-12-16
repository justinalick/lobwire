#!/usr/bin/env python3
"""Generate synthetic Nasdaq TotalView-ITCH 5.0 fixtures for lobwire v0.4.

Nothing here comes from Nasdaq data. Symbols are made up (every one starts
with "LW"), prices follow a seeded random walk, and order references, match
numbers, and timestamps are synthetic. No real Nasdaq bytes are used or
committed (ROADMAP.md, v0.4; data policy).

The byte layout is written by hand from the Nasdaq TotalView-ITCH 5.0
specification, revision of April 28, 2023 (the latest entry in its Appendix A
revision log, verified 2026-12-14):
  https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf
The specification is linked, not copied. This generator is an implementation
of the layout independent of the C++ parser: it shares no code or tables with
it, so a misread offset has to be made twice, in two languages, to go
unnoticed. The third-party differential reference (v0.4, PR 2) is the check
against a misreading of the spec itself.

Wire rules used (spec, "Data Types"):
  - integers are big-endian and unsigned unless noted (none are noted);
  - alpha fields are ASCII, left justified, padded on the right with spaces;
  - Price(4) is a u32 with 4 implied decimals, Price(8) a u64 with 8;
  - timestamps are u48 nanoseconds since midnight.
Every message starts with type (1), stock locate (u16), tracking number
(u16), timestamp (u48): 11 bytes.

File framing (BinaryFILE 1.00, nasdaqtrader.com binaryfile.pdf, verified
2026-12-14): each message is preceded by a u16 big-endian payload length; a
zero-length message marks the end of the session.

Outputs, in fixtures/itch/ by default:
  messages.hex  one ITCH message per line (payload only, no length prefix),
                lowercase hex
  expected.txt  one line per message: the field values the message must
                decode to, written from the values before encoding, so the
                oracle depends on no decoder (format in expected_line)

--binaryfile PATH also writes the same messages as a BinaryFILE with the
end-of-session marker. --orders N scales the order flow (benchmarks use a
large N into the build directory; the committed fixtures use the default).

The output is deterministic for a given --seed. Rerun after changing this
script and commit the result:
  python3 scripts/gen-itch-fixtures.py
"""

import argparse
import os
import random
import struct

# Field kinds: u16, u32, u48, u64 are big-endian unsigned integers; "c" is a
# one-byte alpha; ("a", n) is an n-byte alpha.
U16, U32, U48, U64, C = "u16", "u32", "u48", "u64", "c"


def A(n):
    return ("a", n)


COMMON = [("locate", U16), ("tracking", U16), ("timestamp", U48)]

# Body fields after the 11-byte common prefix, in wire order, and the total
# message length the spec gives (checked against the field sizes below).
LAYOUT = {
    "S": (12, [("event_code", C)]),
    "R": (39, [("stock", A(8)), ("market_category", C), ("financial_status", C),
               ("round_lot_size", U32), ("round_lots_only", C), ("issue_classification", C),
               ("issue_subtype", A(2)), ("authenticity", C), ("short_sale_threshold", C),
               ("ipo_flag", C), ("luld_tier", C), ("etp_flag", C),
               ("etp_leverage_factor", U32), ("inverse", C)]),
    "H": (25, [("stock", A(8)), ("trading_state", C), ("reserved", C), ("reason", A(4))]),
    "Y": (20, [("stock", A(8)), ("reg_sho_action", C)]),
    "L": (26, [("mpid", A(4)), ("stock", A(8)), ("primary_market_maker", C),
               ("market_maker_mode", C), ("participant_state", C)]),
    "V": (35, [("level1", U64), ("level2", U64), ("level3", U64)]),
    "W": (12, [("breached_level", C)]),
    "K": (28, [("stock", A(8)), ("release_time", U32), ("release_qualifier", C),
               ("ipo_price", U32)]),
    "J": (35, [("stock", A(8)), ("reference_price", U32), ("upper_price", U32),
               ("lower_price", U32), ("extension", U32)]),
    "h": (21, [("stock", A(8)), ("market_code", C), ("halt_action", C)]),
    "A": (36, [("order_ref", U64), ("side", C), ("shares", U32), ("stock", A(8)),
               ("price", U32)]),
    "F": (40, [("order_ref", U64), ("side", C), ("shares", U32), ("stock", A(8)),
               ("price", U32), ("attribution", A(4))]),
    "E": (31, [("order_ref", U64), ("executed_shares", U32), ("match_number", U64)]),
    "C": (36, [("order_ref", U64), ("executed_shares", U32), ("match_number", U64),
               ("printable", C), ("execution_price", U32)]),
    "X": (23, [("order_ref", U64), ("cancelled_shares", U32)]),
    "D": (19, [("order_ref", U64)]),
    "U": (35, [("original_order_ref", U64), ("new_order_ref", U64), ("shares", U32),
               ("price", U32)]),
    "P": (44, [("order_ref", U64), ("side", C), ("shares", U32), ("stock", A(8)),
               ("price", U32), ("match_number", U64)]),
    "Q": (40, [("shares", U64), ("stock", A(8)), ("cross_price", U32),
               ("match_number", U64), ("cross_type", C)]),
    "B": (19, [("match_number", U64)]),
    "I": (50, [("paired_shares", U64), ("imbalance_shares", U64),
               ("imbalance_direction", C), ("stock", A(8)), ("far_price", U32),
               ("near_price", U32), ("current_reference_price", U32), ("cross_type", C),
               ("price_variation", C)]),
    "N": (20, [("stock", A(8)), ("interest_flag", C)]),
    "O": (48, [("stock", A(8)), ("open_eligibility", C), ("min_price", U32),
               ("max_price", U32), ("near_execution_price", U32),
               ("near_execution_time", U64), ("lower_collar", U32),
               ("upper_collar", U32)]),
}

SIZE = {U16: 2, U32: 4, U48: 6, U64: 8, C: 1}


def field_size(kind):
    return kind[1] if isinstance(kind, tuple) else SIZE[kind]


for _t, (_len, _fields) in LAYOUT.items():
    assert 1 + sum(field_size(k) for _, k in COMMON + _fields) == _len, _t


def encode_field(kind, v):
    if kind == U16:
        return struct.pack(">H", v)
    if kind == U32:
        return struct.pack(">I", v)
    if kind == U48:
        assert 0 <= v < 1 << 48
        return struct.pack(">Q", v)[2:]
    if kind == U64:
        return struct.pack(">Q", v)
    n = 1 if kind == C else kind[1]
    b = v.encode("ascii")
    assert len(b) <= n, (kind, v)
    return b.ljust(n, b" ")


def expected_field(kind, v):
    if kind in (U16, U32, U48, U64):
        return str(v)
    n = 1 if kind == C else kind[1]
    return "[" + v.ljust(n) + "]"


def encode(t, values):
    length, fields = LAYOUT[t]
    out = t.encode("ascii")
    for name, kind in COMMON + fields:
        out += encode_field(kind, values[name])
    assert len(out) == length
    return out


def expected_line(t, values):
    """Format: type, then every field after the type in wire order, space
    separated. Integers in decimal; alpha fields as the raw ASCII, padded to
    the field width, in square brackets (so a space-only field is visible)."""
    _, fields = LAYOUT[t]
    return " ".join([t] + [expected_field(k, values[n]) for n, k in COMMON + fields])


# Made-up symbols. One fills all 8 bytes, one is a single letter.
SYMBOLS = [
    ("LWAA", 182.5), ("LWBB", 41.07), ("LWCC", 3.2150), ("LWDDDDDD", 1250.0),
    ("LWE", 0.0412), ("LWFF", 77.77),
]
MPIDS = ["LWMM", "LWXX", "LWQQ"]
PRICE_MAX = 2_000_000_000  # spec: max Price(4) is 200,000.0000


class LiveRefs:
    """Live order refs of one stock locate, in insertion order.

    Behaves as a read-only sequence for rng.choice: len() and [k] give the
    same answer as the list comprehension over Day.orders that this replaces,
    so the output for a given seed is unchanged. A Fenwick tree over insertion
    slots makes add, remove and the k-th lookup O(log n) instead of O(n), so
    generating N orders is O(N log N) rather than O(N^2).
    """

    def __init__(self):
        self.refs = []    # slot -> ref, in insertion order (slots never reused)
        self.tree = [0]   # 1-based Fenwick tree of 0/1 "slot is live" flags
        self.slot = {}    # live ref -> slot
        self.top = 1      # largest power of two <= len(self.refs), at least 1

    def __len__(self):
        return len(self.slot)

    def add(self, ref):
        self.refs.append(ref)
        i = len(self.refs)
        # New node i covers slots (i - lowbit(i), i]; sum the children.
        total, j, low = 1, 1, i & -i
        while j < low:
            total += self.tree[i - j]
            j <<= 1
        self.tree.append(total)
        self.slot[ref] = i - 1
        while self.top * 2 <= i:
            self.top *= 2

    def remove(self, ref):
        i = self.slot.pop(ref) + 1
        while i < len(self.tree):
            self.tree[i] -= 1
            i += i & -i

    def __getitem__(self, k):
        if not 0 <= k < len(self.slot):
            raise IndexError(k)
        pos, rem, step = 0, k + 1, self.top
        while step:
            nxt = pos + step
            if nxt < len(self.tree) and self.tree[nxt] < rem:
                pos = nxt
                rem -= self.tree[nxt]
            step >>= 1
        return self.refs[pos]


class Day:
    def __init__(self, rng):
        self.rng = rng
        self.msgs = []
        self.ts = 4 * 3600 * 10**9 + rng.randrange(10**6)  # 04:00 plus jitter
        self.tracking = 0
        self.next_ref = rng.randrange(10**6, 10**8)
        self.next_match = rng.randrange(10**5, 10**7)
        self.orders = {}  # ref -> [locate, side, shares, price, stock]
        self.live = {}    # locate -> LiveRefs
        self.matches = []
        self.books = {}

    def emit(self, t, locate, **fields):
        self.ts += self.rng.randrange(1, 50_000)
        self.tracking = (self.tracking + self.rng.randrange(0, 3)) % 65536
        values = {"locate": locate, "tracking": self.tracking, "timestamp": self.ts}
        values.update(fields)
        self.msgs.append((t, values))

    def match(self):
        self.next_match += self.rng.randrange(1, 4)
        self.matches.append(self.next_match)
        return self.next_match


def price4(x):
    return max(1, min(PRICE_MAX, int(round(x * 10_000))))


def build(seed, n_orders, max_live=0):
    rng = random.Random(seed)
    d = Day(rng)
    d.emit("S", 0, event_code="O")
    locates = {}
    for i, (sym, px) in enumerate(SYMBOLS):
        loc = i + 1
        locates[sym] = loc
        d.books[loc] = (sym, price4(px))
        d.emit("R", loc, stock=sym, market_category=rng.choice("QGSNAPZV "),
               financial_status=rng.choice("DEQSGHJKCN "), round_lot_size=100,
               round_lots_only=rng.choice("YN"), issue_classification=rng.choice("ACEFIL"),
               issue_subtype=rng.choice(["C", "Z", "EM", "AI"]), authenticity="P",
               short_sale_threshold=rng.choice("YN "), ipo_flag=rng.choice("YN "),
               luld_tier=rng.choice("12 "), etp_flag=rng.choice("YN "),
               etp_leverage_factor=rng.choice([0, 1, 2, 3]), inverse=rng.choice("YN"))
        d.emit("H", loc, stock=sym, trading_state="T", reserved=" ", reason="    ")
        d.emit("Y", loc, stock=sym, reg_sho_action="0")
    for mp in MPIDS:
        sym = rng.choice(SYMBOLS)[0]
        d.emit("L", locates[sym], mpid=mp, stock=sym, primary_market_maker=rng.choice("YN"),
               market_maker_mode=rng.choice("NPSRL"), participant_state=rng.choice("AEWSD"))
    d.emit("V", 0, level1=5_890_000_000_000, level2=5_410_000_000_000,
           level3=4_850_000_000_000)
    d.emit("K", locates["LWE"], stock="LWE", release_time=9 * 3600 + 45 * 60,
           release_qualifier="A", ipo_price=price4(0.0412))
    d.emit("O", locates["LWFF"], stock="LWFF", open_eligibility="N", min_price=price4(60.0),
           max_price=price4(140.0), near_execution_price=price4(77.77),
           near_execution_time=d.ts + 10**9, lower_collar=price4(70.0),
           upper_collar=price4(85.5))
    d.emit("N", locates["LWAA"], stock="LWAA", interest_flag=rng.choice("BSAN"))
    d.emit("S", 0, event_code="S")

    def noii(loc, cross):
        sym, mid = d.books[loc]
        d.emit("I", loc, paired_shares=rng.randrange(0, 10**6),
               imbalance_shares=rng.randrange(0, 10**5),
               imbalance_direction=rng.choice("BSNOP"), stock=sym,
               far_price=price4(mid / 1e4 * 1.01), near_price=price4(mid / 1e4 * 0.995),
               current_reference_price=mid, cross_type=cross,
               price_variation=rng.choice("L123456789ABC "))

    for loc in d.books:
        noii(loc, "O")
    d.emit("S", 0, event_code="Q")
    for loc in d.books:
        sym, mid = d.books[loc]
        d.emit("Q", loc, shares=rng.randrange(0, 5 * 10**6), stock=sym, cross_price=mid,
               match_number=d.match(), cross_type="O")

    for _ in range(n_orders):
        loc = rng.choice(list(d.books))
        sym, mid = d.books[loc]
        mid = max(100, mid + rng.randint(-3, 3) * max(1, mid // 20_000))
        d.books[loc] = (sym, mid)
        live = d.live.setdefault(loc, LiveRefs())
        if max_live and len(live) >= max_live:
            # Steady-state mode: the oldest live order on this locate is
            # deleted, the way stale orders far from a moving price get
            # cancelled on a real feed, so book depth levels off instead of
            # growing for the whole file. Off by default: no rng call is
            # added, so default output is byte-identical.
            ref = live[0]
            d.emit("D", loc, order_ref=ref)
            del d.orders[ref]
            live.remove(ref)
            continue
        r = rng.random()
        if r < 0.45 or len(live) == 0:
            side = rng.choice("BS")
            px = mid - rng.randrange(0, 20) * 100 if side == "B" else mid + rng.randrange(0, 20) * 100
            px = max(1, min(PRICE_MAX, px))
            shares = rng.choice([1, 50, 100, 100, 100, 200, 300, 500, 1000, 2500])
            ref = d.next_ref
            d.next_ref += rng.randrange(1, 8)
            d.orders[ref] = [loc, side, shares, px, sym]
            live.add(ref)
            if rng.random() < 0.15:
                d.emit("F", loc, order_ref=ref, side=side, shares=shares, stock=sym, price=px,
                       attribution=rng.choice(MPIDS))
            else:
                d.emit("A", loc, order_ref=ref, side=side, shares=shares, stock=sym, price=px)
            continue
        ref = rng.choice(live)
        o = d.orders[ref]
        if r < 0.60:
            n = rng.randrange(1, o[2] + 1)
            d.emit("E", loc, order_ref=ref, executed_shares=n, match_number=d.match())
            o[2] -= n
        elif r < 0.63:
            n = rng.randrange(1, o[2] + 1)
            d.emit("C", loc, order_ref=ref, executed_shares=n, match_number=d.match(),
                   printable=rng.choice("YN"), execution_price=max(1, o[3] + rng.randint(-200, 200)))
            o[2] -= n
        elif r < 0.73:
            n = rng.randrange(1, o[2] + 1)
            d.emit("X", loc, order_ref=ref, cancelled_shares=n)
            o[2] -= n
        elif r < 0.85:
            d.emit("D", loc, order_ref=ref)
            o[2] = 0
        elif r < 0.95:
            new = d.next_ref
            d.next_ref += rng.randrange(1, 8)
            shares = rng.choice([100, 200, 300, 500])
            px = max(1, o[3] + rng.randint(-5, 5) * 100)
            d.emit("U", loc, original_order_ref=ref, new_order_ref=new, shares=shares, price=px)
            d.orders[new] = [loc, o[1], shares, px, sym]
            live.add(new)
            o[2] = 0
        else:
            # Trade against a non-displayed order: not on the book, so the
            # spec sends order ref 0 and side "B" (spec 1.5.1).
            d.emit("P", loc, order_ref=0, side="B", shares=rng.choice([100, 200, 1000]),
                   stock=sym, price=mid, match_number=d.match())
        if o[2] == 0:
            del d.orders[ref]
            live.remove(ref)
        if rng.random() < 0.01:
            noii(loc, rng.choice("OCHA"))
        if rng.random() < 0.003 and d.matches:
            d.emit("B", loc, match_number=rng.choice(d.matches))

    # Rare and administrative messages, each at least once.
    sym = "LWCC"
    loc = locates[sym]
    d.emit("H", loc, stock=sym, trading_state="H", reserved=" ", reason="LUDP")
    d.emit("J", loc, stock=sym, reference_price=price4(3.2), upper_price=price4(3.52),
           lower_price=price4(2.88), extension=1)
    d.emit("h", loc, stock=sym, market_code="Q", halt_action="H")
    d.emit("h", loc, stock=sym, market_code="Q", halt_action="T")
    d.emit("H", loc, stock=sym, trading_state="T", reserved=" ", reason="    ")
    d.emit("Y", loc, stock=sym, reg_sho_action="1")
    d.emit("W", 0, breached_level="1")
    d.emit("K", locates["LWE"], stock="LWE", release_time=0, release_qualifier="C", ipo_price=0)

    # Edge values: every integer field at or near its maximum. The order is
    # added and fully removed, so the fixture stays a consistent book.
    d.emit("A", 65535, order_ref=2**64 - 1, side="S", shares=2**32 - 1, stock="LWDDDDDD",
           price=2**32 - 1)
    d.emit("E", 65535, order_ref=2**64 - 1, executed_shares=2**32 - 2, match_number=2**64 - 1)
    d.emit("X", 65535, order_ref=2**64 - 1, cancelled_shares=1)
    d.emit("V", 0, level1=2**64 - 1, level2=2**63, level3=0)
    d.emit("I", 65535, paired_shares=2**64 - 1, imbalance_shares=2**64 - 1,
           imbalance_direction="P", stock="LWDDDDDD", far_price=0, near_price=2**32 - 1,
           current_reference_price=PRICE_MAX, cross_type="A", price_variation=" ")
    d.ts = (1 << 48) - 1 - 10**6  # timestamp near the u48 maximum
    d.emit("B", 65535, match_number=2**64 - 1)

    for loc in d.books:
        noii(loc, "C")
    d.emit("S", 0, event_code="M")
    for loc in d.books:
        sym, mid = d.books[loc]
        d.emit("Q", loc, shares=rng.randrange(0, 5 * 10**6), stock=sym, cross_price=mid,
               match_number=d.match(), cross_type="C")
    d.emit("S", 0, event_code="E")
    d.emit("S", 0, event_code="C")
    return d.msgs


def main():
    root = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--seed", type=int, default=20261214)
    ap.add_argument("--orders", type=int, default=1500)
    ap.add_argument("--out", default=os.path.join(root, "fixtures", "itch"))
    ap.add_argument("--binaryfile", help="also write a BinaryFILE here")
    ap.add_argument("--max-live", type=int, default=0,
                    help="cap live orders per stock locate by deleting the oldest (0: no cap); "
                         "bounds book depth, for pipeline runs")
    ap.add_argument("--no-text", action="store_true", help="skip messages.hex and expected.txt")
    args = ap.parse_args()

    msgs = build(args.seed, args.orders, args.max_live)
    types = {t for t, _ in msgs}
    assert types == set(LAYOUT), sorted(set(LAYOUT) - types)

    if not args.no_text:
        os.makedirs(args.out, exist_ok=True)
        with open(os.path.join(args.out, "messages.hex"), "w") as fh, \
             open(os.path.join(args.out, "expected.txt"), "w") as fe:
            for t, v in msgs:
                fh.write(encode(t, v).hex() + "\n")
                fe.write(expected_line(t, v) + "\n")
    if args.binaryfile:
        with open(args.binaryfile, "wb") as fb:
            for t, v in msgs:
                m = encode(t, v)
                fb.write(struct.pack(">H", len(m)) + m)
            fb.write(b"\x00\x00")
    print(f"{len(msgs)} messages, {len(types)} types")


if __name__ == "__main__":
    main()
