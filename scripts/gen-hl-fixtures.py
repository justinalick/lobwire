#!/usr/bin/env python3
"""Generate synthetic Hyperliquid websocket fixtures for lobwire v0.2.

Every byte is made up: prices follow a seeded random walk, hashes and
addresses are random. Nothing here comes from a recording. The message shapes
follow the Hyperliquid docs, "Websocket > Subscriptions" (WsBook, WsTrade[],
WsBbo), verified 2026-12-13:
https://hyperliquid.gitbook.io/hyperliquid-docs/for-developers/api/websocket/subscriptions

Prices obey "Tick and lot size": at most 5 significant figures (integers
always allowed) and at most MAX_DECIMALS - szDecimals decimals (6 for perps,
8 for spot); sizes have at most szDecimals decimals.

Outputs, in fixtures/hyperliquid/:
  coins.txt          coin, market (perp|spot), szDecimals
  messages.jsonl     one websocket text frame per line
  expected.txt       the exact integers each frame must parse to, one line per
                     frame (see the format in write_expected); an oracle that
                     does not depend on any JSON parser

The output is deterministic for a given --seed. Rerun after changing this
script and commit the result:
  python3 scripts/gen-hl-fixtures.py
"""

import argparse
import json
import os
import random

COINS = [
    # name, market, szDecimals
    ("BTC", "perp", 5),
    ("ETH", "perp", 4),
    ("SOL", "perp", 2),
    ("kPEPE", "perp", 0),
    ("@1", "spot", 2),
]
START_PX = {"BTC": 97000.0, "ETH": 3600.0, "SOL": 190.0, "kPEPE": 0.0185, "@1": 0.0042}


def px_decimals(market, sz_dec):
    return (6 if market == "perp" else 8) - sz_dec


def quantize_px(x, max_dec):
    """Round a float to a valid Hyperliquid price, returned as an integer in
    units of 10^-max_dec."""
    if x >= 10**5:
        return int(round(x)) * 10**max_dec  # integers are always valid
    # 5 significant figures.
    digits = 0
    v = x
    while v < 10**4 and digits < max_dec:
        v *= 10
        digits += 1
    units = int(round(x * 10**digits))
    return units * 10 ** (max_dec - digits)


def fmt_decimal(units, dec, rng):
    """Format an integer in units of 10^-dec as a decimal string, in one of the
    spellings a valid feed could use: minimal, with a trailing '.0', or padded
    with trailing zeros."""
    int_part, frac = divmod(units, 10**dec) if dec else (units, 0)
    frac_s = str(frac).rjust(dec, "0") if dec else ""
    frac_s = frac_s.rstrip("0")
    style = rng.random()
    if not frac_s:
        if style < 0.6:
            return f"{int_part}.0"
        if style < 0.9:
            return f"{int_part}"
        return f"{int_part}.00"
    if style < 0.9:
        return f"{int_part}.{frac_s}"
    return f"{int_part}.{frac_s}0"


def rand_hex(rng, nbytes):
    return "0x" + "".join(f"{rng.randrange(256):02x}" for _ in range(nbytes))


def level(rng, px_units, sz_dec, px_dec):
    sz_units = rng.randrange(1, 10 ** (sz_dec + 3))
    n = rng.choice([1, 1, 1, 2, 3, 5, 12])
    return (px_units, sz_units, n), {
        "px": fmt_decimal(px_units, px_dec, rng),
        "sz": fmt_decimal(sz_units, sz_dec, rng),
        "n": n,
    }


def book_side(rng, mid, sign, count, sz_dec, px_dec):
    """count distinct strictly monotone valid prices away from mid."""
    out_int, out_json = [], []
    x = mid
    last = None
    while len(out_int) < count:
        x *= 1 + sign * rng.uniform(0.00005, 0.0008)
        p = quantize_px(x, px_dec)
        if p <= 0 or p == last:
            continue
        last = p
        i, j = level(rng, p, sz_dec, px_dec)
        out_int.append(i)
        out_json.append(j)
    return out_int, out_json


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--seed", type=int, default=20261213)
    ap.add_argument("--books", type=int, default=50)
    ap.add_argument("--trades", type=int, default=250)
    ap.add_argument("--bbos", type=int, default=250)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "fixtures", "hyperliquid"))
    args = ap.parse_args()
    rng = random.Random(args.seed)
    os.makedirs(args.out, exist_ok=True)

    mids = dict(START_PX)
    t = 1_781_000_000_000  # ms
    kinds = ["l2Book"] * args.books + ["trades"] * args.trades + ["bbo"] * args.bbos
    rng.shuffle(kinds)

    frames, expected = [], []
    for kind in kinds:
        t += rng.randrange(1, 600)
        coin, market, sz_dec = rng.choice(COINS)
        pdec = px_decimals(market, sz_dec)
        mids[coin] *= 1 + rng.gauss(0, 0.0005)
        mid = mids[coin]

        if kind == "l2Book":
            nb = 20 if rng.random() < 0.9 else rng.randrange(0, 20)
            na = 20 if rng.random() < 0.9 else rng.randrange(0, 20)
            bi, bj = book_side(rng, mid, -1, nb, sz_dec, pdec)
            ai, aj = book_side(rng, mid, +1, na, sz_dec, pdec)
            # Both key orders are seen in the wild: the docs list
            # coin, levels, time; the open-source server emits coin, time, levels.
            if rng.random() < 0.5:
                data = {"coin": coin, "time": t, "levels": [bj, aj]}
            else:
                data = {"coin": coin, "levels": [bj, aj], "time": t}
            frames.append({"channel": "l2Book", "data": data})
            flat = " ".join(f"{p} {s} {n}" for p, s, n in bi + ai)
            expected.append(f"L {coin} {t} {nb} {na} {flat}".rstrip())
        elif kind == "trades":
            count = rng.choice([1, 1, 1, 1, 2, 2, 3, 5, 8, 40]) if rng.random() > 0.005 else 0
            arr, exp = [], []
            for _ in range(count):
                side = rng.choice("AB")
                p = quantize_px(mid * (1 + rng.uniform(-0.0005, 0.0005)), pdec)
                s = rng.randrange(1, 10 ** (sz_dec + 3))
                tid = rng.randrange(1 << 50)
                h = rand_hex(rng, 32)
                buyer, seller = rand_hex(rng, 20), rand_hex(rng, 20)
                tr = {"coin": coin, "side": side,
                      "px": fmt_decimal(p, pdec, rng), "sz": fmt_decimal(s, sz_dec, rng)}
                # Docs order puts hash before time; the server's own example
                # puts time first.
                if rng.random() < 0.5:
                    tr.update({"hash": h, "time": t})
                else:
                    tr.update({"time": t, "hash": h})
                tr.update({"tid": tid, "users": [buyer, seller]})
                arr.append(tr)
                exp.append(f"{coin} {side} {p} {s} {t} {tid} {h[2:]} {buyer[2:]} {seller[2:]}")
            frames.append({"channel": "trades", "data": arr})
            expected.append(f"T {count} " + " ".join(exp) if exp else "T 0")
        else:
            sides = []
            exp = []
            for sign in (-1, +1):
                if rng.random() < 0.03:
                    sides.append(None)
                    exp.append("-")
                    continue
                p = quantize_px(mid * (1 + sign * rng.uniform(0.00005, 0.0004)), pdec)
                (pi, si, ni), j = level(rng, p, sz_dec, pdec)
                sides.append(j)
                exp.append(f"{pi} {si} {ni}")
            frames.append({"channel": "bbo", "data": {"coin": coin, "time": t, "bbo": sides}})
            expected.append(f"B {coin} {t} {exp[0]} {exp[1]}")

    with open(os.path.join(args.out, "coins.txt"), "w") as f:
        f.write("# coin market szDecimals (synthetic fixture scale table)\n")
        for c, m, s in COINS:
            f.write(f"{c} {m} {s}\n")
    with open(os.path.join(args.out, "messages.jsonl"), "w") as f:
        for fr in frames:
            f.write(json.dumps(fr, separators=(",", ":")) + "\n")
    with open(os.path.join(args.out, "expected.txt"), "w") as f:
        for e in expected:
            f.write(e + "\n")


if __name__ == "__main__":
    main()
