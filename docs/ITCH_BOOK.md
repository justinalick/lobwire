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
other than `B` or `S`, and a full order or level pool. Strict on purpose: a real feed that trips one of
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
| Level order | Per (locate, side), a doubly linked list best first; the best level's index sits in a flat 65,536 x 2 table. |

A new level is placed by walking from the best level, so its cost grows with its distance from the top
of the book. A sorted array or a price ladder may do better; the book benchmark (step 3) decides, not
this document.

## How it is checked

- `tests/support/itch_book_model.hpp`: a slow reference model (`std::map` levels, `std::deque` queues)
  with the same semantics and the same error for the same input.
- `tests/itch_book_test.cpp`:
  - Hand-built cases for level order, time priority, partial fills, replace, every error, both
    capacity limits, and extreme values.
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
  the redundant check was removed.

Not yet checked: the final book after a real sample file against itchcpp's `BookManager`. That comes
with the book benchmark in step 3, run locally only, with PASS or FAIL published and no book content.
