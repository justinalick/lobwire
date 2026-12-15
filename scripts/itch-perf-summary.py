#!/usr/bin/env python3
"""Summarize the perf phase of scripts/itch-bench-box.sh.

Usage: scripts/itch-perf-summary.py results/<machine-id>/perf

Per row: median over rounds of counts per message, with the same round's
setup-only process for the same corpus (corpus load, registration) subtracted.
Top-down percentages cover the whole process, setup included, and are not
corrected; the summary prints the setup share of cycles so that can be judged.
"""
import glob
import json
import os
import re
import statistics
import sys

EVENTS = ["cycles", "instructions", "branches", "branch-misses", "L1-dcache-load-misses",
          "LLC-load-misses", "dTLB-load-misses", "ld_blocks.store_forward"]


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


def messages(bench_json):
    b = json.load(open(bench_json))["benchmarks"][0]
    per_iter = round(b["items_per_second"] * b["cpu_time"] * 1e-9)
    return b["iterations"] * per_iter


def main():
    d = sys.argv[1]
    rows, setup_share = {}, {}
    for path in sorted(glob.glob(os.path.join(d, "*-r*-basic.csv"))):
        m = re.match(r"(large|fixtures)-(\w+)-(\w+)-r(\d+)-basic\.csv", os.path.basename(path))
        if not m or m[2] == "setup":
            continue
        corpus, parser, workload, r = m[1], m[2], m[3], m[4]
        setup, _ = read_counts(os.path.join(d, f"setup-{corpus}-r{r}-basic.csv"))
        counts, _ = read_counts(path)
        _, td = read_counts(path.replace("-basic.csv", "-topdown.csv"))
        n = messages(path.replace("-basic.csv", "-bench.json"))
        net = {k: (v - setup.get(k, 0.0)) / n for k, v in counts.items()}
        key = (corpus, workload, parser)
        rows.setdefault(key, []).append((net, td))
        if counts.get("cycles"):
            setup_share.setdefault(key, []).append(setup.get("cycles", 0.0) / counts["cycles"])

    present = [e for e in EVENTS if any(e in net for runs in rows.values() for net, _ in runs)]
    print("Counts per message, median over rounds, setup subtracted.\n")
    print("| Corpus | Workload | Parser | " + " | ".join(present) + " | IPC | rounds |")
    print("| --- | --- | --- | " + " | ".join("---" for _ in present) + " | --- | --- |")
    for key in sorted(rows):
        runs = rows[key]
        med = {e: statistics.median(net.get(e, float("nan")) for net, _ in runs) for e in present}
        ipc = med["instructions"] / med["cycles"] if med.get("cycles") else float("nan")
        cells = " | ".join(f"{med[e]:.3f}" if med[e] < 10 else f"{med[e]:.1f}" for e in present)
        print(f"| {key[0]} | {key[1]} | {key[2]} | {cells} | {ipc:.2f} | {len(runs)} |")

    names = sorted({k for runs in rows.values() for _, td in runs for k in td})
    print("\nTop-down level 1 (percent of slots, whole process, median over rounds):\n")
    if not names:
        print("(no top-down metrics recorded)")
        return
    print("| Corpus | Workload | Parser | " + " | ".join(names) + " | setup share of cycles |")
    print("| --- | --- | --- | " + " | ".join("---" for _ in names) + " | --- |")
    for key in sorted(rows):
        runs = rows[key]
        vals = [statistics.median(td.get(k, float("nan")) for _, td in runs) for k in names]
        share = statistics.median(setup_share.get(key, [float("nan")]))
        print(f"| {key[0]} | {key[1]} | {key[2]} | " + " | ".join(f"{v:.1f}" for v in vals)
              + f" | {100 * share:.1f}% |")


if __name__ == "__main__":
    main()
