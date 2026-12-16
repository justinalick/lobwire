#!/usr/bin/env bash
# Sends the committed synthetic ITCH fixtures over UDP loopback with
# lobwire_itch_udp_send and checks them with lobwire_itch_udp_recv --book.
# Passes only if the receiver saw every datagram in order and the book
# accepted every update. Used as a ctest; not a measurement.
#
# Usage: feed-loopback-smoke.sh <lobwire_itch_udp_send> <lobwire_itch_udp_recv>
set -euo pipefail
send=$1
recv=$2
out=$(mktemp)
trap 'rm -f "$out"; kill "$rpid" 2>/dev/null || true' EXIT

"$recv" --book --timeout-s 20 > "$out" &
rpid=$!
port=""
for _ in $(seq 100); do
  port=$(sed -n 's/^listening on port \([0-9]*\).*/\1/p' "$out")
  [ -n "$port" ] && break
  sleep 0.05
done
[ -n "$port" ] || { echo "receiver did not start"; cat "$out"; exit 1; }

# Full 1472-byte datagrams (a few dozen for the fixture day) at 10,000
# datagrams/s: the whole day fits in a default socket buffer, so a receiver
# that a loaded CI runner starves for a while still loses nothing. Loss
# handling is tested in tests/feed_test.cpp, not here.
"$send" --fixtures --port "$port" --rate 10000
rc=0
wait "$rpid" || rc=$?
cat "$out"
exit $rc
