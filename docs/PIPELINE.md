# Wire-to-book pipeline (v0.5)

`lobwire_itch_pipeline` receives lobwire datagrams (docs/FEED.md) from `lobwire_itch_udp_send` over
UDP loopback, decodes ITCH, and applies the order messages (A, F, E, C, X, D, U) to a `Book`, timing
each order message at every stage. Loopback is the kernel's local delivery path with no NIC, interrupt
coalescing or wire time: these numbers are not comparable with a feed handler on a real network.

## Stamps

All stamps come from one counter, `bench/latency/clock.hpp` (invariant TSC with LFENCE on x86,
CNTVCT with ISB on ARM), which the sender and the receiver share because they run on one box.

| Stamp | Taken | Thread |
| --- | --- | --- |
| T0 | Intended send time, from the datagram header (the sender's timetable) | sender |
| T1 | After `recvmmsg` returns the batch holding the datagram | receive |
| T2 | After the message is decoded into a book event; in split mode also when the push starts | receive |
| T4 | After the book thread takes the event from the ring (split only) | book |
| T5 | After `Book::apply` returns | book (fused: receive) |

The plan had a T3 "after the ring push". It is not in the event: once pushed, the slot belongs to the
consumer, so a stamp taken after the push cannot travel with it. The ring stage is T4 - T2, which
covers the push call, the wait in the ring and the cross-core transfer. The push call alone is timed on
the receive thread in its own histogram, outside the sum.

Stages are differences of consecutive stamps, so for every message they add up to T5 - T0. Each
includes waiting: T2 - T1 for the k-th message of a datagram includes the decode (and, fused, the book
updates) of messages 0 to k-1. That is the latency each message saw.

Each stamp costs a fenced counter read, about 23 ns on the container's Xeon; the harness measures and
prints that overhead. It is inside every stage sample and is not subtracted.

## Topologies

- **fused**: one pinned thread receives, decodes and applies.
- **split**: receive and decode on one core, book on another, joined by the v0.1.1 `SpscRing` (65,536
  events, padding per architecture). A full ring makes the receive thread spin, which is backpressure:
  the socket buffer fills next, and a drop ends the run. Spins are counted.

Both topologies convert each order message into the same 56-byte event and apply it through the same
code, so the only difference between them is the ring and the second core.

## Coordinated omission

T0 is when the timetable said the datagram should leave, not when it did. A stall anywhere (sender,
kernel, receive thread, ring, book) adds to T5 - T0 for every message queued behind it, so the tail
cannot hide its own backlog. The sender reports its own lateness. A run that loses a datagram ends with
FAIL: its percentiles cover only what arrived, so they are kept for diagnosis and never published as
latency. Rates that lose data are reported as the rate limit, not as latency.

## Rates

- Fixed rate: `--rate D` datagrams per second. On the 1M-order synthetic corpus a 1,472-byte datagram
  holds about 41 messages.
- File clock: `--speedup X` follows the ITCH timestamps of the file divided by X. Quiet gaps longer
  than 1 ms (after scaling) are cut to 1 ms, so pre-market quiet or a synthetic file's end-of-day
  events cannot stretch a run; bursts keep their shape. On the synthetic corpus the timestamps are
  generated, not real, so only the sample file's file-clock runs say anything about real traffic.

## Running it

`scripts/pipeline-bench-box.sh` (estimate, build, run) does the bare-metal run: the book benchmark,
the optional sample-file book check (PASS or FAIL plus mean ns per message), a rate sweep (default
10,000 to 200,000 datagrams/s, five rounds) and file-clock replays (default 10x, three rounds), fused
and split alternating which goes first per round (an interleaved A/B in one session). Sender, receive
and book threads sit on three distinct cores. On a licensed sample file the pipeline prints no counts
(`--hide-counts`) and the sender's output stays on the box, so only timings are published.
`scripts/pipeline-smoke.sh` runs both topologies on the fixtures in CI.

The sweep only runs rates the consumer can keep up with. It skips rates over 80% of the book
capacity that the book benchmark measures (`CAPACITY.txt` lists them), and it stops at the first rate
where both modes lose datagrams in round 0. An overloaded run says nothing about latency: the socket
buffer fills, the queue grows until a datagram is dropped, and the receiver ends the run at the gap.

The harness refuses to run unpinned, without an invariant counter, or under a hypervisor unless given
`--dev`, and marks such output NOT PUBLISHABLE.

## Container check (not a measurement)

A one-round script test on the shared 4-vCPU container (hypervisor, `--dev`), 1M-order corpus at
20,000 datagrams/s, passed in both topologies with every datagram in order. End-to-end p50 was about
21 us fused and 25 us split, but tails were in the milliseconds in both and moved between runs by more
than the difference: a shared vCPU decides nothing here. Which topology wins is for the bare-metal run.

## Corpus depth (2026-12-16 partial run)

The first bare-metal run used the 5M-order synthetic corpus as generated for v0.4. Its six symbols'
books never stop growing (peak 1.5M live orders, 583k levels, about 50k levels per side), and
inserting or removing a level in a sorted array costs time in proportion to depth. In the container
the book's cost rose through the file from 171 to 1,979 ns per message. On c7i the mean was 1.42 us
per message and on c8g about 1.0 us, so every rate from 25,000 datagrams/s up (about 1M messages/s)
overloaded both machines and ended at a lost datagram. At 10,000 datagrams/s c7i fell behind near the
end of the file: end-to-end p50 was 43 to 52 us but p99 was 210 to 350 ms. c8g kept up (p99 about
110 us).
No latency from that run is a pipeline result; the data is kept on the `hw-results-v05-20261216`
branch for the record.

The pipeline corpus is now generated with `--max-live 4000`: once a symbol has 4,000 live orders, the
oldest is deleted, the way stale orders far from a moving price get cancelled. Depth levels off and
the cost stays flat at about 190 ns per message in the container. The cap is a modeling choice, not
a fact about Nasdaq; the sample file's ns-per-message line is the real-data figure.

In the container the pipeline lost datagrams at 100,000 datagrams/s while the book benchmark
implied a capacity of 148,000. Receive, parse and per-message stamping cost more than the book
alone. Whether that gap holds on bare metal is unmeasured.

## Replay timeout (2026-12-17 rerun)

`--timeout-s` used to be a deadline for the whole run. A 10x file-clock replay of the 1 GiB sample
prefix lasts about 293 s, so all six replays on both machines stopped at 120 s with "timed out
waiting for datagrams" while datagrams were still arriving in order. It is now an idle timeout: the
run fails only after that long with no datagram. On a licensed run the stage counts and the failing
datagram number print as "hidden" (an empty CSV field) instead of -1 and 0.
