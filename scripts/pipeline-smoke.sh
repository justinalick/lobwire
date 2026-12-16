#!/usr/bin/env bash
# Runs lobwire_itch_pipeline in both topologies on the committed synthetic
# fixtures, fed by lobwire_itch_udp_send over loopback. Passes only if each
# run receives every datagram in order and the book accepts every update.
# A ctest; --dev because CI runners are shared VMs. Not a measurement.
#
# Usage: pipeline-smoke.sh <lobwire_itch_udp_send> <lobwire_itch_pipeline>
set -euo pipefail
send=$1
pipe=$2
out=$(mktemp)
ppid_=""
trap 'rm -f "$out"; [ -n "$ppid_" ] && kill "$ppid_" 2>/dev/null || true' EXIT

for mode in fused split; do
  : > "$out"
  "$pipe" --mode "$mode" --dev --timeout-s 20 --label smoke > "$out" &
  ppid_=$!
  port=""
  for _ in $(seq 100); do
    port=$(sed -n 's/^listening on port \([0-9]*\).*/\1/p' "$out")
    [ -n "$port" ] && break
    sleep 0.05
  done
  [ -n "$port" ] || { echo "pipeline did not start"; cat "$out"; exit 1; }
  # A few dozen full datagrams at 10,000/s: fits in a default socket buffer.
  "$send" --fixtures --port "$port" --rate 10000
  rc=0
  wait "$ppid_" || rc=$?
  ppid_=""
  cat "$out"
  [ "$rc" -eq 0 ] || exit "$rc"
  grep -q '^PASS' "$out"
done
