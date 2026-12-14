#!/usr/bin/env python3
"""Summarize the perf phase of scripts/hl-bench-box.sh.

Usage: scripts/hl-perf-summary.py results/<machine-id>/perf

Per build, parser, and channel: median over rounds of counts per frame, with
the same round's setup-only process (corpus load plus validation) subtracted.
Top-down percentages cover the whole process, setup included; setup is about
1 percent of each process's cycles, so they are not corrected.
"""
import glob
import json
import os
import re
import statistics
import sys

CHANNELS = {0: "all", 1: "l2Book", 2: "trades", 3: "bbo"}


def read_counts(path):
    counts, metrics = {}, {}
    if not os.path.exists(path):
        return counts, metrics
    for line in open(path):
        f = line.rstrip("\n").split(",")
        if len(f) < 3 or line.startswith("#"):
            continue
        event = f[2].split(":")[0]
        try:
            counts[event] = float(f[0])
        except ValueError:
            pass  # <not counted> or <not supported>
        if len(f) >= 7 and f[5].strip() and f[6].strip():
            try:
                metrics[f[6].split()[-1]] = float(f[5])
            except ValueError:
                pass
    return counts, metrics


def frames(bench_json):
    b = json.load(open(bench_json))["benchmarks"][0]
    per_iter = round(b["items_per_second"] * b["cpu_time"] * 1e-9)
    return b["iterations"] * per_iter


def main():
    d = sys.argv[1]
    rows = {}
    for path in sorted(glob.glob(os.path.join(d, "*-ch*-r*-basic.csv"))):
        m = re.match(r"(\w+)-(lobwire|simdjson)-ch(\d)-r(\d+)-basic\.csv", os.path.basename(path))
        kind, parser, ch, r = m[1], m[2], int(m[3]), m[4]
        setup, _ = read_counts(os.path.join(d, f"{kind}-setup-r{r}-basic.csv"))
        counts, _ = read_counts(path)
        _, td = read_counts(path.replace("-basic.csv", "-topdown.csv"))
        n = frames(path.replace("-basic.csv", "-bench.json"))
        net = {k: (v - setup.get(k, 0.0)) / n for k, v in counts.items()}
        rows.setdefault((kind, ch, parser), []).append((net, td))

    events = ["cycles", "instructions", "branches", "branch-misses", "L1-icache-load-misses",
              "L1-dcache-load-misses"]
    for kind in ("native", "portable"):
        print(f"\n## {kind}\n")
        print("| Channel | Parser | cycles/frame | instructions/frame | IPC | branch misses/frame "
              "| branch miss % | L1i misses/frame | L1d misses/frame | rounds |")
        print("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |")
        for ch in (1, 2, 3, 0):
            for parser in ("lobwire", "simdjson"):
                runs = rows.get((kind, ch, parser))
                if not runs:
                    continue
                med = {e: statistics.median(r[0].get(e, float("nan")) for r in runs) for e in events}
                ipc = med["instructions"] / med["cycles"]
                miss = 100 * med["branch-misses"] / med["branches"]
                print(f"| {CHANNELS[ch]} | {parser} | {med['cycles']:,.0f} | {med['instructions']:,.0f} "
                      f"| {ipc:.2f} | {med['branch-misses']:.1f} | {miss:.2f} "
                      f"| {med['L1-icache-load-misses']:.1f} | {med['L1-dcache-load-misses']:.1f} | {len(runs)} |")
        print(f"\nTop-down level 1, {kind} (percent of slots, median over rounds):\n")
        names = sorted({k for runs in rows.values() for _, td in runs for k in td})
        if not names:
            print("(no top-down metrics recorded)")
            continue
        print("| Channel | Parser | " + " | ".join(names) + " |")
        print("| --- | --- | " + " | ".join("---" for _ in names) + " |")
        for ch in (1, 2, 3, 0):
            for parser in ("lobwire", "simdjson"):
                runs = rows.get((kind, ch, parser))
                if not runs:
                    continue
                vals = [statistics.median(td.get(k, float("nan")) for _, td in runs) for k in names]
                print(f"| {CHANNELS[ch]} | {parser} | " + " | ".join(f"{v:.1f}" for v in vals) + " |")


if __name__ == "__main__":
    main()
