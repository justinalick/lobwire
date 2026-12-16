# Replay transport (v0.5)

`include/lobwire/feed/` carries ITCH messages from a replay sender to the pipeline receiver over UDP on
one box. It is lobwire's own framing, not an exchange protocol: Nasdaq delivers TotalView-ITCH over
MoldUDP64, which v0.5 leaves out of scope (see ROADMAP). Loopback UDP measures the kernel's local
delivery path, with no NIC, interrupt coalescing or wire time; nothing measured here is comparable to a
feed handler on a real network.

## Datagram

| Offset | Size | Field | Notes |
| --- | --- | --- | --- |
| 0 | 4 | magic | `LWIT` |
| 4 | 1 | version | 1 |
| 5 | 1 | flags | bit 0: end of stream; no messages follow, ever |
| 6 | 2 | count | messages in this datagram |
| 8 | 8 | seq | from 0, +1 per datagram |
| 16 | 8 | t0 | intended send time, in the sender's counter ticks |
| 24 | ... | messages | each a u16 big-endian length, then the ITCH message |

The header is little-endian: sender and receiver are the same box, and lobwire builds only for x86-64
and AArch64. The message block uses the BinaryFILE and MoldUDP64 length prefix, so messages are copied
from a file unchanged. ITCH's zero-length end-of-session marker travels as the end flag instead.

`feed::parse` checks the whole framing (magic, version, flags, every length, count) before it hands
over the first message, so a malformed datagram delivers nothing. It does not decode messages; the
receiver passes each to `itch::decode`.

## Coordinated omission

The sender keeps a timetable: datagram `i` is due at `t0_i = start + i x period`. It spins until `t0_i`,
writes `t0_i` into the header, and sends. `t0` is when the datagram should have left, not when it did.
If the sender or the receiver falls behind, latency measured from `t0` grows with the backlog instead of
hiding it (the measured system cannot slow down its own load). The sender also reports how many sends
started a whole period or more late, and the worst lateness. `--rate 0` sends back to back and stamps
each datagram with the time its send starts; that mode has no timetable and is only for stress.

Both ends read the same counter (`bench/latency/clock.hpp`: invariant TSC on x86, CNTVCT on ARM),
which is shared by every core of one box. A `t0` from another box would mean nothing.

## Loss

There is no recovery. `feed::SequenceTracker` accepts only the next sequence number; a gap (lost
datagrams) or a stale datagram (repeated or late) ends the run, and the counts say what happened. A
datagram longer than the receive buffer is reported (`-EMSGSIZE`), never cut.

## Receiver

`UdpReceiver::poll` is one non-blocking `recvmmsg(2)` into preallocated buffers: no allocation,
exceptions or locks. The receiver busy-polls; `rcvbuf` requests a socket buffer, and the size the kernel
granted is reported, since Linux caps requests at `net.core.rmem_max` for unprivileged processes.

## Tools

- `lobwire_itch_udp_send (--file F | --fixtures) --port P [--rate D | --speedup X] [--max-bytes 1472]
  [--max-messages N] [--cpu K] [--pack-only]`: packs everything before the timed loop, then stamps and
  sends. `--speedup` follows the file's ITCH timestamps (docs/PIPELINE.md).
- `lobwire_itch_udp_recv [--port 0] [--book] [--rcvbuf B] [--cpu K]`: checks sequence, framing and
  decode, optionally applies every message to a `Book`, and prints PASS or FAIL. Per-stage latency is
  `lobwire_itch_pipeline` (docs/PIPELINE.md).

## How it is checked

- `tests/feed_test.cpp`: the fixture day packed at five size limits and parsed back to the same
  messages; every malformed datagram (and every cut of a good one) rejected before delivery; the
  sequence tracker's gap and stale counts; the fixture day over 127.0.0.1, one message per datagram,
  arriving whole and in order; an oversized datagram reported, not cut.
- `scripts/feed-loopback-smoke.sh` (ctest `itch_udp_loopback_smoke`): the two tools end to end on
  the fixtures, with the book.

In the container (shared vCPU, directional only), the 1M-order synthetic corpus in 24,330 datagrams
passed with the book at 20,000 datagrams/s (about 830,000 messages/s). Back to back, and at
200,000 datagrams/s with the book, the receiver fell behind and the run ended on the first gap, as
designed. Where that limit sits on real hardware is what the step 5 rate sweep measures.
