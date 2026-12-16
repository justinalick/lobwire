# ITCH order book (v0.5, step 1)

`include/lobwire/itch/book.hpp` holds a full-market, order-level book for Nasdaq TotalView-ITCH 5.0:
every stock locate and every resting order, in one object. Plan and later steps:
[ROADMAP.md](../ROADMAP.md#v05-end-to-end-wire-to-book-pipeline).

## What it applies

| Message | Effect |
| --- | --- |
| `A` Add Order, `F` Add Order with MPID | New order at the back of its price level's queue. |
| `E` Order Executed, `C` Order Executed with Price | Shares come off the order; at zero it is removed. `C`'s execution price does not move the order. |
| `X` Order Cancel | Shares come off the order; at zero it is removed. |
| `D` Order Delete | Order removed. |
| `U` Order Replace | Original removed; the new reference joins the back of the queue at the new price, same side and locate. |
| Everything else | No change. |

Errors leave the book unchanged and are returned to the caller: duplicate reference, unknown reference,
a message locate that differs from the order's, a reduction larger than the remaining shares, a side
other than `B` or `S`, and a full order pool, level pool, or level-array arena. Strict on purpose: a real feed that trips one of
these means the book is already wrong, and silently continuing would hide it.

## Structure

All memory comes from a fixed capacity given to the constructor. Updates and queries never allocate,
throw, or lock (tested: `tests/itch_alloc_test.cpp`).

| Part | Choice |
| --- | --- |
| Orders | Fixed pool of 32-byte records linked by 32-bit indices; free list through the same link. |
| Order lookup | Open-addressed map, reference to pool index. Linear probing, Fibonacci hashing, backward-shift deletion (no tombstones), load factor at most 0.5. |
| Price levels | Second fixed pool. Each level holds its orders as an intrusive FIFO (time priority) and its share total. |
| Level lookup | Second map keyed by (locate, side, price) packed into 64 bits. |
| Level order | Per (locate, side), a sorted array of (key, level) pairs with the best price last. The key is the price for bids and its complement for asks, so every array ascends. |
| Level arrays | One preallocated arena of 8-byte entries in power-of-two blocks (8 entries and up). A full side moves to a block of the next size; the old block goes on that size's free list. A side keeps its block when it empties. |

The best level is one load from the end of the array. A new level is placed by binary search and
`memmove`; a new best level (the common case near the touch) skips the search and moves nothing. A side
grows a size class only when it passes a new power of two, so the copy is rare.

The arena has its own capacity, `max_level_slots`, and its own error, `kLevelSlotsFull`. Blocks a side
outgrew are reused only by sides growing into that same size, so no fixed multiple of `max_levels` is a
guarantee. The default (4 x `max_levels` + 1024) covers every test and the synthetic corpus; for a real
day, size it from `used_level_slots()` on a representative file (the book benchmark prints it) and
treat the error like a full pool.

### Why not the linked list (step 1's first version)

Step 1 kept each side as a doubly linked list best first and placed a new level by walking from the
best one. On the 1M-order synthetic corpus (deepest side 24,462 levels, 153,157 levels live at the peak)
that replay took 40.3 s against 1.84 s for itchcpp's `BookManager`, in the container (shared vCPU,
directional only): 40 us a message, almost all of it pointer chasing. The sorted array took the same
replay to 0.76 s. A price ladder (an array indexed by price) was not tried: ITCH prices span four
decimal places over a wide range, so a ladder needs a window that moves with the market and a
fallback outside it, which is more code than the measurement asks for.

The synthetic corpus is harsher than a real book in one way: its mid price random-walks and cancels
pick live orders uniformly, so stale levels pile up far from the touch and new levels land deep in the
arrays. The sample-file run in step 6 shows how a real day compares.

## How it is checked

- `tests/support/itch_book_model.hpp`: a slow reference model (`std::map` levels, `std::deque` queues)
  with the same semantics and the same error for the same input.
- `tests/itch_book_test.cpp`:
  - Hand-built cases for level order, time priority, partial fills, replace, every error, all three
    capacity limits (including level-array block reuse), and extreme values.
  - The committed fixtures, with book state compared to the model after every message.
  - 360,000 random operations over six seeds with tiny pools, so every error path is hit; error and
    state compared after every operation.
  - The order map against `std::unordered_map` under heavy collisions.
  - 400 mutated copies of the fixture day (messages dropped, repeated or swapped; references,
    locates, share counts, sides and replace targets garbled; every fourth stream with tiny pools),
    with the result of every message and the final state compared to the model.
- Structural checks (`check_book` in the same header): levels strictly ordered, each level's total and
  count equal to its orders, order lookup agreeing with the level walk, live counts adding up. Run at
  the end of every model comparison.
- `fuzz/itch_book_fuzz.cpp`: libFuzzer under ASan+UBSan, 8 bytes per operation on four locates and 48
  references with small pools; same error from book and model on every operation, then full state and
  the structural checks. 60 s in CI on every push, corpus kept across runs. A planted bug (zero-share
  asks left on the book) was found at the second operation. A deliberately narrow one (replace into a
  full level pool, only when the old order had exactly 7 shares) was not found in 90 s: the fuzzer
  finds ordinary bugs fast, not every corner.
- Mutation check (2026-12-16): nine deliberate bugs (wrong backward-shift condition, inverted level
  order, broken FIFO link, kept zero-share orders, stale level totals, each missing capacity check, a
  missing locate check) each fail the suite. A tenth mutant survived because its check was redundant;
  the redundant check was removed. After the switch to sorted arrays, nine more (ask key not
  complemented, block not copied on growth, wrong fast-path test, insert or erase `memmove` dropped,
  erase fast path always taken, off-by-one growth test, outgrown block leaked, depth reversed) each
  fail the suite; the leaked block is caught only by the arena unit test.
- `tests/itch_book_differential_test.cpp`: lobwire's Book against itchcpp v1.6.4's `BookManager` on the
  fixtures and on three valid 150,000-operation random streams over five locates and wide prices; every
  level of every side compared at the end. Only valid streams: itchcpp ignores invalid operations
  instead of reporting them.

## Sample-file check

`lobwire_itch_book_check <file> [--max-bytes N]` feeds a user-downloaded BinaryFILE to both books in
64 MiB chunks, compares the best bid and ask of every locate seen at each chunk boundary, and every level
of every side at the end. It prints only PASS or FAIL with a reason: no counts, prices, or symbols. On
the synthetic 1M-order corpus it passes with 1 MB chunks; with a planted bug (cancels one share short)
it fails at the first chunk boundary. A real sample file has not been run yet; that happens on the
bare-metal box in step 6.

## Throughput (container, directional only)

`lobwire_itch_book_bench`, 1M-order synthetic corpus, 5 repetitions with random interleaving, shared
4-vCPU Intel Xeon (2.1 GHz) container (not valid for claims; the bare-metal run in step 6 is):

| Row | lobwire | itchcpp | Ratio |
| --- | --- | --- | --- |
| File to book (decode included), lobwire construction timed | 2.35 M msg/s | 0.63 M msg/s | 3.7x |
| Decoded order messages to book, construction untimed | 2.49 M msg/s | 0.60 M msg/s | 4.2x |

itchcpp's `BookManager` does more per message than lobwire's Book: it builds a `std::string` symbol on
each add and computes a best bid and offer after every message. Those are part of the baseline as
shipped, so the ratio measures the libraries, not the data structure alone.
