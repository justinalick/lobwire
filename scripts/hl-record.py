#!/usr/bin/env python3
"""Record Hyperliquid websocket market data for local lobwire benchmarks.

Subscribes to l2Book, trades, and bbo for the given coins on the public
endpoint and writes every text frame verbatim, one per line, to a git-ignored
directory under captures/. Also saves the info endpoint's perp meta response
and a coins.txt scale table in the format lobwire's tests and benchmarks read.

Output files: messages.jsonl (frames, verbatim), recv_ns.txt (local receive
time of each frame in Unix nanoseconds, same line order), session.json
(counts, start and end, why it stopped; written even on Ctrl-C or error),
meta.json and coins.txt.

The public l2Book feed is throttled (about one snapshot per coin every 18 s
was observed on 2026-12-13), so an l2Book corpus needs a long recording or
many coins; trades and bbo arrive far more often.

Recorded data never goes into git or CI artifacts: Hyperliquid's terms for
redistributing recorded market data have not been reviewed (ROADMAP.md, data
fixtures rule 5). Committed fixtures are synthetic (scripts/gen-hl-fixtures.py).

Requires Python 3.9+ and the websockets package (tested with 17.4):
  python3 -m pip install 'websockets>=13'

Example:
  python3 scripts/hl-record.py --coins BTC,ETH,SOL --minutes 10

API reference (verified 2026-12-13):
  https://hyperliquid.gitbook.io/hyperliquid-docs/for-developers/api/websocket
"""

import argparse
import asyncio
import datetime as dt
import json
import os
import subprocess
import sys
import time
import urllib.request

WS_URL = "wss://api.hyperliquid.xyz/ws"
INFO_URL = "https://api.hyperliquid.xyz/info"
CHANNELS = ("l2Book", "trades", "bbo")
# The server closes connections idle for 60 s; ping well inside that
# (docs: "Heartbeats").
PING_SECONDS = 30

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))


def fetch_meta(info_url):
    req = urllib.request.Request(
        info_url,
        data=json.dumps({"type": "meta"}).encode(),
        headers={"Content-Type": "application/json"},
    )
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.load(r)


def check_ignored(path):
    """Refuse to write anywhere git would track.

    git check-ignore exits 0 if ignored, 1 if not, and 128 on error, which
    includes a path outside the repository (safe: git cannot track it)."""
    probe = os.path.join(path, "messages.jsonl")
    inside = os.path.commonpath([os.path.realpath(path), os.path.realpath(REPO)]) == os.path.realpath(REPO)
    res = subprocess.run(["git", "-C", REPO, "check-ignore", "-q", probe], capture_output=True, text=True)
    if res.returncode == 0:
        return
    if res.returncode == 1:
        sys.exit(f"refusing to record into {path}: not git-ignored. Use a path under captures/.")
    if inside:
        sys.exit(f"cannot confirm {path} is git-ignored (git: {res.stderr.strip()}); refusing to record")
    print(f"note: {path} is outside the repository", flush=True)


async def record(args, out_dir, coins, session):
    try:
        from websockets.asyncio.client import connect
    except ImportError:
        sys.exit("needs the websockets package, version 13 or newer: python3 -m pip install 'websockets>=13'")

    counts = session["frames_by_channel"]
    stop_at = time.monotonic() + args.minutes * 60
    session["end_reason"] = "duration reached"
    with open(os.path.join(out_dir, "messages.jsonl"), "w", encoding="utf-8", newline="\n") as f, \
            open(os.path.join(out_dir, "recv_ns.txt"), "w") as fts:
        async with connect(args.ws_url, max_size=1 << 24, ping_interval=None) as ws:
            for coin in coins:
                for ch in args.channels:
                    await ws.send(json.dumps({"method": "subscribe", "subscription": {"type": ch, "coin": coin}}))
            next_ping = time.monotonic() + PING_SECONDS
            while True:
                now = time.monotonic()
                if now >= stop_at or (args.max_frames and session["frames"] >= args.max_frames):
                    if args.max_frames and session["frames"] >= args.max_frames:
                        session["end_reason"] = "frame limit reached"
                    break
                if now >= next_ping:
                    await ws.send('{"method":"ping"}')
                    next_ping = now + PING_SECONDS
                try:
                    msg = await asyncio.wait_for(ws.recv(), timeout=min(next_ping, stop_at) - now)
                except asyncio.TimeoutError:
                    continue
                except Exception as e:  # connection closed: stop, keep what we have
                    session["end_reason"] = f"connection ended: {type(e).__name__}"
                    break
                recv_ns = time.time_ns()
                if isinstance(msg, bytes):
                    msg = msg.decode("utf-8")
                if "\n" in msg:
                    # Compact JSON never contains a raw newline; one would break
                    # the one-frame-per-line format.
                    session["end_reason"] = "frame contained a newline (format assumption broken)"
                    raise RuntimeError(session["end_reason"])
                f.write(msg + "\n")
                fts.write(f"{recv_ns}\n")
                session["frames"] += 1
                session["bytes"] += len(msg.encode("utf-8"))
                try:
                    ch = json.loads(msg).get("channel", "?")
                except ValueError:
                    ch = "<invalid json>"
                counts[ch] = counts.get(ch, 0) + 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--coins", default="BTC,ETH,SOL", help="comma-separated perp coins (default: %(default)s)")
    ap.add_argument("--channels", default=",".join(CHANNELS), help="subset of l2Book,trades,bbo")
    ap.add_argument("--minutes", type=float, default=10.0)
    ap.add_argument("--max-frames", type=int, default=0, help="stop after this many frames (0: no limit)")
    ap.add_argument("--out", default=None, help="output directory (default: captures/hyperliquid/<UTC time>)")
    ap.add_argument("--ws-url", default=WS_URL, help=argparse.SUPPRESS)
    ap.add_argument("--info-url", default=INFO_URL, help=argparse.SUPPRESS)
    args = ap.parse_args()
    args.channels = [c for c in args.channels.split(",") if c]
    for c in args.channels:
        if c not in CHANNELS:
            sys.exit(f"unsupported channel {c!r}; choose from {', '.join(CHANNELS)}")
    coins = [c for c in args.coins.split(",") if c]

    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out_dir = os.path.abspath(args.out or os.path.join(REPO, "captures", "hyperliquid", stamp))
    os.makedirs(out_dir, exist_ok=True)
    check_ignored(out_dir)

    meta = fetch_meta(args.info_url)
    with open(os.path.join(out_dir, "meta.json"), "w") as f:
        json.dump(meta, f)
    universe = {a["name"]: a for a in meta["universe"]}
    with open(os.path.join(out_dir, "coins.txt"), "w") as f:
        f.write("# coin market szDecimals (from the info endpoint's meta response)\n")
        for c in coins:
            if c not in universe:
                sys.exit(f"{c!r} is not a perp in the meta response")
            f.write(f"{c} perp {universe[c]['szDecimals']}\n")

    print(f"recording {','.join(args.channels)} for {','.join(coins)} into {out_dir}", flush=True)
    print("captured data is for local use only and must not be committed or shared", flush=True)
    session = {
        "endpoint": args.ws_url,
        "coins": coins,
        "channels": list(args.channels),
        "started_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
        "ended_utc": None,
        "end_reason": "not started",
        "frames": 0,
        "bytes": 0,
        "frames_by_channel": {},
        "recorder": "scripts/hl-record.py",
    }
    status = 0
    try:
        asyncio.run(record(args, out_dir, coins, session))
    except KeyboardInterrupt:
        session["end_reason"] = "interrupted"
    except BaseException as e:  # still write session.json, then report
        if session["end_reason"] in ("not started", "duration reached"):
            session["end_reason"] = f"error: {type(e).__name__}: {e}"
        status = 1
    finally:
        session["ended_utc"] = dt.datetime.now(dt.timezone.utc).isoformat()
        with open(os.path.join(out_dir, "session.json"), "w") as f:
            json.dump(session, f, indent=2)
    print(f"{session['frames']} frames, {session['bytes']} bytes, {session['end_reason']}: "
          f"{session['frames_by_channel']}", flush=True)
    sys.exit(status)


if __name__ == "__main__":
    main()
