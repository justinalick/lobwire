#!/usr/bin/env bash
# Download a Nasdaq TotalView-ITCH 5.0 sample file that YOU choose, for local
# benchmarking and checking only.
#
# Nothing this script downloads may be committed, uploaded as a CI artifact,
# or redistributed from this repository (ROADMAP.md, data fixtures). The
# destination, data/, is git-ignored. Use of the file is governed by Nasdaq's
# terms, which this repository has not reviewed; read them before using the
# data for anything published.
#
# Source (listing verified 2026-12-14):
#   https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/
# Files named MMDDYYYY.NASDAQ_ITCH50.gz are gzip-compressed BinaryFILE ITCH
# 5.0 (u16 big-endian length before each message). They are 3.5 to 5.6 GB
# compressed. Other names in that directory (S*-v50.txt.gz, itch50_*.gz) have
# not been checked here; lobwire_itch_check tells you whether one parses.
#
# Usage:
#   scripts/fetch-itch-sample.sh FILE [--head-bytes N] [--dest DIR]
#     FILE          a file name from the listing, e.g. 01302020.NASDAQ_ITCH50.gz
#     --head-bytes  stream-decompress and keep only the first N bytes of the
#                   decompressed file (the download stops early); the cut tail
#                   message is ignored by the tools. Without it, the whole .gz
#                   is downloaded and checked against its .md5sum if one exists.
#     --dest        destination directory (default data/itch in the repo)
#
# Then, for example:
#   build/bench/lobwire_itch_check data/itch/01302020.NASDAQ_ITCH50.head
#   LOBWIRE_ITCH_FILE=data/itch/01302020.NASDAQ_ITCH50.head build/bench/lobwire_itch_bench

set -euo pipefail

BASE="https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/data/itch"
FILE=""
HEAD=""

while [ $# -gt 0 ]; do
  case "$1" in
    --head-bytes) HEAD="$2"; shift 2 ;;
    --dest) DEST="$2"; shift 2 ;;
    -h|--help) sed -n '2,32p' "$0"; exit 0 ;;
    -*) echo "unknown option $1" >&2; exit 1 ;;
    *) FILE="$1"; shift ;;
  esac
done

if [ -z "$FILE" ]; then
  echo "usage: $0 FILE [--head-bytes N] [--dest DIR]  (see $BASE/)" >&2
  exit 1
fi
case "$FILE" in
  */*|*..*) echo "FILE must be a bare file name from the listing" >&2; exit 1 ;;
esac

cat <<NOTICE
Source: $BASE/$FILE
This is Nasdaq data. Its use is governed by Nasdaq's terms, not by this
repository's license. Do not commit, upload, or redistribute it.
Destination (git-ignored): $DEST
NOTICE

mkdir -p "$DEST"
if [ -n "$HEAD" ]; then
  out="$DEST/${FILE%.gz}.head"
  # head closes the pipe after N bytes; curl and gzip then stop. Their
  # SIGPIPE exit is expected, so pipefail is relaxed for this one pipeline.
  set +o pipefail
  curl -fsSL "$BASE/$FILE" | gzip -dc | head -c "$HEAD" > "$out"
  set -o pipefail
  echo "wrote $(wc -c < "$out") bytes to $out"
else
  out="$DEST/$FILE"
  curl -fL -C - -o "$out" "$BASE/$FILE"
  if curl -fsSL -o "$out.md5sum" "$BASE/$FILE.md5sum"; then
    want=$(grep -oiE '[0-9a-f]{32}' "$out.md5sum" | head -1 | tr 'A-F' 'a-f')
    have=$(md5sum "$out" | awk '{print $1}')
    if [ "$want" != "$have" ]; then
      echo "md5 mismatch: want $want, have $have" >&2
      exit 2
    fi
    echo "md5 ok"
  else
    echo "no .md5sum published for $FILE; integrity not checked"
  fi
  echo "decompress with: gzip -dk $out"
fi
