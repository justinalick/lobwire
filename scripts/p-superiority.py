#!/usr/bin/env python3
"""Probability of superiority with a bootstrap confidence interval.

For two queues A and B measured in independent latency runs (one value of a
percentile per run), P(A faster) is the share of all (a, b) run pairs where
A's value is lower, ties counting half. This is the statistic the v0.1
write-up tables report. With 10 runs per arm it is coarse, so this script
adds a 95% percentile bootstrap interval: resample the runs of each arm with
replacement, independently, recompute the share, and take the 2.5th and
97.5th percentiles over 10,000 resamples (fixed seed, so the output is
reproducible). An interval that contains 0.5 means the data does not show a
difference.

Caveat: the percentile bootstrap is approximate at n = 10 and the interval
is somewhat too narrow at that size. Treat it as a lower bound on the
uncertainty, not an exact coverage guarantee.

usage: p-superiority.py DIR QUEUE_A QUEUE_B [--mode closed|open]
  DIR holds <mode>-<queue>-runN.txt files written by lobwire_latency.
"""

import argparse
import pathlib
import random
import re
import sys

PCTS = ("p50", "p99", "p99.9")


def read_runs(d: pathlib.Path, mode: str, queue: str) -> dict:
    vals = {p: [] for p in PCTS}
    files = sorted(d.glob(f"{mode}-{queue}-run*.txt"))
    for f in files:
        text = f.read_text()
        if "NOT PUBLISHABLE" in text:
            continue
        for p in PCTS:
            m = re.search(rf"^{re.escape(p)}\s+(\d+)\s*$", text, re.M)
            if m:
                vals[p].append(int(m.group(1)))
    return vals


def share(a: list, b: list) -> float:
    s = 0.0
    for x in a:
        for y in b:
            s += 1.0 if x < y else 0.5 if x == y else 0.0
    return s / (len(a) * len(b))


def bootstrap(a: list, b: list, n: int = 10_000, seed: int = 1) -> tuple:
    rng = random.Random(seed)
    out = []
    for _ in range(n):
        ra = [rng.choice(a) for _ in a]
        rb = [rng.choice(b) for _ in b]
        out.append(share(ra, rb))
    out.sort()
    return out[int(0.025 * n)], out[int(0.975 * n) - 1]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("dir", type=pathlib.Path)
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--mode", default="closed", choices=("closed", "open"))
    o = ap.parse_args()
    va = read_runs(o.dir, o.mode, o.a)
    vb = read_runs(o.dir, o.mode, o.b)
    for p in PCTS:
        a, b = va[p], vb[p]
        if not a or not b:
            print(f"{p}: no data", file=sys.stderr)
            return 1
        lo, hi = bootstrap(a, b)
        verdict = "no difference shown" if lo <= 0.5 <= hi else (
            f"{o.a} faster" if lo > 0.5 else f"{o.b} faster")
        print(f"{p:6s} n={len(a)}x{len(b)}  P({o.a} faster)={share(a, b):.2f}  "
              f"95% CI [{lo:.2f}, {hi:.2f}]  {verdict}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
