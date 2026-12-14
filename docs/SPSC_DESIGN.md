# SpscRing design

`lobwire::SpscRing<T, Capacity, PadBytes = kDefaultPadBytes>` (128 on x86-64, 64 elsewhere) in
[`include/lobwire/spsc_ring.hpp`](../include/lobwire/spsc_ring.hpp) is a bounded, lock-free,
single-producer single-consumer ring. This document records each design decision, why it is
correct, what it costs, and the alternative that was rejected. Memory-ordering arguments are made
against the C++20 memory model ([intro.races], [atomics.order]), not against x86 TSO: the ring
must be correct on AArch64, where the hardware reorders far more.

## 1. Index representation and full versus empty (issue #2)

**Choice.** Two monotonic `std::uint64_t` counters: `write_` (number of elements ever pushed,
owned by the producer) and `read_` (number of elements ever popped, owned by the consumer). A
slot index is `counter & (Capacity - 1)`.

- Empty: `write_ == read_`.
- Full: `write_ - read_ == Capacity`.
- Occupancy: `write_ - read_`, always in `[0, Capacity]`.

**Why no slot is wasted.** The classic wrapped-index ring stores indices already reduced modulo
`Capacity`, which makes "full" and "empty" both look like `head == tail` unless one slot is
sacrificed or a separate flag is kept. Monotonic counters keep the difference unambiguous, so all
`Capacity` slots are usable. This matters for small rings: `Capacity = 1` is a valid one-element
mailbox, which a wrapped-index ring cannot express without the extra slot.

**Overflow.** Two arguments, and the second makes the first unnecessary:

1. Unreachability. At 10^9 pushes per second, 2^64 pushes take about 584 years.
2. Wrap is correct anyway. Unsigned arithmetic is modulo 2^64 ([basic.fundamental]), and the
   true occupancy is always in `[0, Capacity]`, so `write_ - read_` computed mod 2^64 equals it
   exactly even when `write_` has wrapped and `read_` has not. Because `Capacity` is a power of
   two it divides 2^64, so `counter & mask` gives the same slot before and after the wrap.

The second argument is tested, not assumed: a test-only constructor
(`SpscRing(spsc_start_index, start)`) starts both counters near `UINT64_MAX`, and
`CorrectAcrossCounterWrapAtUint64Max` and `FullDetectedWhenWriteCounterHasWrappedButReadHasNot`
push and pop across the wrap at every fill level.

**Rejected.** Wrapped 32-bit indices with a sacrificed slot (wastes a slot, and 32-bit wrap is
reachable in seconds, so the wrap argument would have to carry the whole weight). A separate
"full" flag (a third shared variable with its own ordering, more cache traffic).

## 2. Capacity (issue #3)

**Choice.** Compile-time template parameter, constrained by the concept
`SpscRingCapacity<N>`: nonzero power of two. Violations fail to compile.

**Why.** A mask is one AND; `%` by a runtime value is an integer division (tens of cycles on
x86-64), and `%` by a non-power-of-two constant is a multiply-and-shift sequence. More
importantly, power-of-two capacity is what makes the wrap argument in section 1 hold.

**Why a `requires` clause rather than `static_assert`.** A constraint is checkable from a test:
`requires { typename SpscRing<int, 3>; }` is `false` rather than a hard error, so the unit tests
assert that `0`, `3`, and `1000` are rejected without needing a separate compile-must-fail target.

**Runtime capacity.** Not supported. It would cost a load of the mask on every operation, an
allocation at construction, and either a heap pointer indirection to the slots or a flexible
array trick. No v0.1 use case needs it. Revisit only if a later stage needs capacity chosen from
configuration, and measure the cost then.

## 3. Memory ordering, per atomic (issue #4)

There are two atomics. `write_` is stored only by the producer; `read_` is stored only by the
consumer. Each side therefore needs at most one synchronizes-with edge in each direction. Neither
side loads its own atomic on the fast path: it reads a private plain copy (`write_own_`,
`read_own_`; see section 4, "Private own index"). The ring's destructor and `size_approx` still
load both atomics.

| Operation | Where | Order | Why it is sufficient | Why weaker is wrong |
| --- | --- | --- | --- | --- |
| `write_own_` (plain) | producer, `try_emplace` | none | Only the producer reads or writes it, so there is no race; it always equals the producer's last store to `write_`. | Not applicable. |
| `read_.load` | producer, `try_emplace`, only when the cache says full | acquire | Synchronizes with the consumer's release store in `pop`. Everything the consumer did before that store (reading the element through `front`, moving out of it, running its destructor) happens-before the producer's placement new into the same slot. | With relaxed, the new construction is not ordered after the consumer's reads and destructor of the old element: a data race on the slot bytes, so undefined behavior. On AArch64 this is a real reordering, not a theoretical one. |
| `write_.store(w + 1)` | producer, `try_emplace` | release | Synchronizes with the consumer's acquire load of `write_`. Every write made while constructing the element happens-before the consumer's read of it. | With relaxed, the consumer can observe the new count and read a partially constructed element. |
| `read_own_` (plain) | consumer, `front` and `pop` | none | Only the consumer reads or writes it; same argument as `write_own_`. | Not applicable. |
| `write_.load` | consumer, `front`, only when the cache says empty | acquire | Pairs with the producer's release store; the element's construction happens-before the consumer's access through the returned pointer. | With relaxed, reading the element is a data race with its construction. |
| `read_.store(r + 1)` | consumer, `pop` | release | Pairs with the producer's acquire load of `read_`. The consumer's reads and destruction of the element happen-before the producer's reuse of the slot. | With relaxed, the producer may overwrite the slot while the consumer (or its destructor call) is still reading it. |
| `read_.load` | either, `size_approx` | acquire | The consumer stored `r` only after acquire-loading some `w' >= r`. Synchronizing with that store orders the consumer's load of `w'` before our load of `write_`, so read-read coherence gives `w >= w' >= r`. | With relaxed, a third thread can see a new `read_` and an old `write_`, and `w - r` wraps to a huge number. |
| `write_.load` | either, `size_approx` | relaxed | The result is advisory and orders no element access; the bound `w >= r` comes from the acquire above. | Already the weakest order. |
| both loads | destructor | relaxed | The contract requires the destructor not to run concurrently with either side, so the caller has already established happens-before (for example by joining the threads). | Already the weakest order. |

**Why not `seq_cst`.** Sequential consistency adds a single total order over all `seq_cst`
operations. The ring's correctness only needs the two pairwise release/acquire edges above; no
reasoning in this file depends on a total order across both variables. On x86-64 a `seq_cst`
store compiles to `xchg` (or `mov` plus `mfence`), a full barrier on every push and pop. On
AArch64, `stlr`/`ldar` happen to implement both release/acquire and `seq_cst` for single loads
and stores, so the cost there is smaller, but the stronger order would still be unjustified.

**Why not `consume`.** `memory_order_consume` is promoted to acquire by every mainstream compiler
and its use has been discouraged by the committee since P0371 (2016) pending a redesign. Using it would document an intent the compiler
does not honor.

**No standalone fences.** All synchronization is on the atomic operations themselves. This
matters for TSan, which models release/acquire on atomics precisely but does not fully model
`std::atomic_thread_fence`. A design with fences could be correct and still produce TSan false
negatives or positives.

**`std::atomic<std::uint64_t>::is_always_lock_free`** is asserted. A lock-based fallback
would violate the no-locks rule and change the cost model entirely.

## 4. Cached remote indices (issue #5)

**Choice.** The producer keeps `read_cache_`, a plain (non-atomic) copy of `read_`, and the
consumer keeps `write_cache_`, a copy of `write_`. Each side reloads the remote index (with
acquire) only when its cached view says the ring is full (producer) or empty (consumer).

**Why it reduces traffic.** Without the cache, every push reads `read_` and every pop reads
`write_`. Each of those lines is being written by the other core, so in steady state almost every
operation takes a coherence miss: the line is in Modified state in the other core's cache and has
to be transferred. With the cache, the producer touches `read_`'s line only once per "lap" of the
consumer when the ring is busy, and the consumer touches `write_`'s line only when it has drained
everything it previously saw. In the best case (producer well ahead) the consumer pays one miss
per batch of up to `Capacity` elements. The remaining unavoidable traffic is the slot data itself
and the index line of the side being polled.

**Why a stale cache is safe.** Both counters only increase. A stale `read_cache_` is less than
or equal to the true `read_`, so `write_ - read_cache_` over-estimates occupancy: the producer may
believe the ring is full when it is not (and then reloads), but never believes there is space
when there is none. Symmetrically, a stale `write_cache_` under-estimates what is available, so
the consumer may believe the ring is empty when it is not (and reloads), but never reads a slot
that has not been published. The only time a cached value is used to grant access is after the
acquire reload, which carries the happens-before edge from section 3.

**Why the caches are not atomic.** Each is read and written by exactly one thread. A plain
`std::uint64_t` is correct and lets the compiler keep it in a register across inlined calls.

**Cost.** Two extra words of state and, with the layout below, two extra padded blocks of memory.
Measured effect: not isolated. Boost.Lockfree 1.83 `spsc_queue` does not cache remote indices
(it acquire-loads the other side's index on every push and pop; checked in
`boost/lockfree/spsc_queue.hpp`), so part of any lobwire-versus-Boost gap is this choice, and the
write-up must say so rather than credit it to anything else. A no-cache lobwire variant is not
planned for v0.1.

**Private own index (v0.1.1).** Each side also keeps a plain private copy of its *own* index
(`write_own_` next to `read_cache_`, `read_own_` next to `write_cache_`), so on the fast path the
shared atomics are store-only for their owner. v0.1.0 reloaded the own index from the shared
atomic with relaxed, which is correct (coherence guarantees a thread sees its own latest store)
but touches the line the other core is polling. rigtorp SPSCQueue v2.0.1 uses the private copy.
On a Xeon 8488C it is worth about 50 to 70 ns of round-trip p50 at 64-byte payloads, which is most
of the v0.1.0 gap to rigtorp (docs/v0.1-results.md, v0.1.1). On its own, at 64-byte spacing, it
made p99 worse; with 128-byte spacing (section 5) no p50 difference from rigtorp is shown, p99 is
lower only at 256-byte payloads, and p99.9 is lower at 64 and 256 bytes (bootstrap intervals in
the write-up).

## 5. False-sharing padding (issue #6; revised in v0.1.1)

**Choice.** Each of the four blocks (`write_`; `write_own_` and `read_cache_`; `read_`;
`read_own_` and `write_cache_`) and the start of the slot array is aligned to `PadBytes`, a
template parameter. Its default, `kDefaultPadBytes`, is 128 on x86-64 and 64 elsewhere. The class
is `alignas(PadBytes)` and its size is a multiple of `PadBytes`, so the last slot cannot share a
block with whatever follows the ring in memory.

**Why the private blocks are separate from the index blocks.** `write_` is true sharing: the
consumer must read it. If the producer's private state sat on the same line as `write_`, every
consumer reload of `write_` would pull that line into Shared state, and the producer's next write
to its private state would need an ownership upgrade. Keeping producer-private state off lines
the consumer reads removes that.

**Why 128 on x86-64.** The project started from "hardcode 64 bytes and comment why". The L1 line
is 64 bytes, but Intel's L2 spatial prefetcher fetches lines in 128-byte aligned pairs (Intel 64
and IA-32 Architectures Optimization Reference Manual, section on the L2 streamer and spatial
prefetcher; revision not re-verified). At 64-byte spacing the producer's private block shares a
pair with `write_`, which the consumer polls. Measured on a Xeon 8488C with the private own
index: 128-byte spacing cut ping-pong p99 at 64-byte payloads from 872 to 712 ns and
memory-ordering machine clears from 2.69 to 1.73 per round trip (docs/v0.1-results.md, v0.1.1).

The v0.1.0 null result for 64 vs 128 was measured on the old layout, where each side reloaded its
own index from the shared line. That cost hid the spacing effect. It is not evidence about the
current layout.

**Why 64 elsewhere.** The AArch64 machine measured for v0.1 (Graviton4) was even with rigtorp at
64, and 128 has not been measured there. Apple Silicon reports `hw.cachelinesize: 128` (not
verified on a project machine), so 64 may be wrong there too. The default changes only on a
measurement.

`std::hardware_destructive_interference_size` was rejected: GCC warns (`-Winterference-size`)
that its value depends on `-mtune` and is an ABI hazard in headers, and libc++ shipped it much
later than libstdc++ (version to verify). The right number is a property of the measured machine, not of the compiler.

## 6. Slot storage and object lifetime (issue #7)

**Choice.** Slots are uninitialized storage, `struct Slot { alignas(T) std::byte bytes[sizeof(T)]; }`.
Elements are created with placement new in `try_emplace` and destroyed with `std::destroy_at` in
`pop` and in the ring's destructor. Every access goes through `std::launder`.

**Why not `T slots_[Capacity]`.** That requires `T` to be default constructible, constructs
`Capacity` objects up front (for `std::string` or a type with a non-trivial constructor that is
real work and possibly allocation), and turns a push into an assignment, which for many types is
more expensive than construction and is not what "put a new element here" means.

**Lifetime rules.**
- An object's lifetime starts when placement new completes and ends when `destroy_at` returns
  ([basic.life]).
- Exactly one object lives in a slot at a time. The producer only constructs into a slot after
  the acquire load in section 3 shows the consumer has released it, which is also after the
  previous object was destroyed.
- The storage is reused for many distinct objects. A pointer formed by casting the byte array
  does not automatically point to the current object; `std::launder` ([ptr.launder]) is the
  standard way to obtain one. In practice compilers do not miscompile this without `launder`
  for types without const or reference members, but the code follows the standard rather than
  the practice.

**Requirements on T.**
- Nothrow destructible (`static_assert`), because `pop` and the destructor cannot report failure.
- Constructible from the arguments passed to `try_emplace`. If that constructor throws, `write_`
  has not been advanced, so the ring is unchanged (strong guarantee). Tested by
  `ThrowingConstructorLeavesRingUnchanged`. Hot-path code should use types with `noexcept`
  constructors; the ring's own operations are `noexcept` whenever `T`'s are.
- `try_pop` additionally requires move assignment. Consumers that want no copy at all use
  `front()` and `pop()`.

## 7. API shape (issue #8)

| Function | Side | Behavior |
| --- | --- | --- |
| `try_emplace(args...)` | producer | Constructs in place. `false` if full; nothing is constructed. |
| `try_push(const T&)`, `try_push(T&&)` | producer | Thin wrappers over `try_emplace`. |
| `front()` | consumer | Pointer to the oldest element, or `nullptr` if empty. Stable until `pop`. |
| `pop()` | consumer | Destroys the oldest element. Precondition: non-empty. |
| `try_pop(T& out)` | consumer | Move-assigns the oldest element into `out` and pops it. `false` if empty. |
| `empty()`, `size_approx()` | either | Snapshots; can be stale on return. |
| `capacity()` | either | `Capacity`. |

All results are `[[nodiscard]]`: ignoring a failed `try_push` silently drops data.

**Why `front`/`pop`.** A market data consumer typically reads a message and acts on it; copying it
out first is wasted work for large payloads. `front` gives in-place access, and the slot is not
released until `pop`.

**Why `pop` is unchecked.** Checking would need an acquire load of `write_` (or reuse of the
cached value with its own reasoning) on every pop. The intended pattern is
`if (auto* p = q.front()) { use(*p); q.pop(); }`, where the check has already been done.

**No blocking API.** Spinning, yielding, or futex waits are policy decisions for the caller and
are out of scope for v0.1.

## 8. Destruction (issue #8)

The destructor destroys every element between `read_` and `write_`. It must not run concurrently
with either side, which the caller guarantees by joining or otherwise synchronizing with both
threads first. That external synchronization is what makes relaxed loads correct in the
destructor. Tested by `EveryConstructedElementIsDestroyedExactlyOnce`,
`DestructorDestroysElementsLeftAcrossWrap`, and the ASan job's leak check on `MoveOnlyType`.

The ring is neither copyable nor movable. Moving it would move the atomics and the slots while
pointers from `front()` might still be live, and there is no meaningful concurrent move.

## 9. What is not provided

No multiple producers or consumers, no dynamic resizing, no blocking wait, no batched
push or pop, no inter-process (shared memory) use. Batching may be measured later as an
experiment; it changes the release frequency, not the ordering argument.

## Tests that back this document

| Claim | Test |
| --- | --- |
| Empty ring fails `try_pop`, size 0 | `NewRingIsEmpty` |
| Exactly `Capacity` pushes succeed | `FullAfterExactlyCapacityPushes` |
| FIFO across many wraps of the slot index | `FifoAcrossManyWraparounds` |
| Correct across 2^64 counter wrap | `CorrectAcrossCounterWrapAtUint64Max`, `FullDetectedWhenWriteCounterHasWrappedButReadHasNot` |
| Lifetime: each object destroyed exactly once | `EveryConstructedElementIsDestroyedExactlyOnce`, `DestructorDestroysElementsLeftAcrossWrap`, `FailedPushConstructsNothing` |
| Strong guarantee on throwing constructor | `ThrowingConstructorLeavesRingUnchanged` |
| Move-only and allocating `T` | `MoveOnlyType`, `NonTrivialTypeWithHeapStorage` |
| Over-aligned `T` | `SlotsRespectAlignmentOfT` |
| Invalid capacity and padding rejected at compile time | `static_assert`s at the top of `tests/spsc_ring_test.cpp` |
| No allocation in push/pop | `tests/spsc_ring_alloc_test.cpp` (Release builds; sanitizer runtimes own `operator new`) |
| Cross-thread ordering | Stress test (issue #13, next PR) under TSan and on ARM |

## Stress test (issue #13)

`stress/spsc_stress.cpp` runs one producer and one consumer thread over a strictly increasing
sequence and fails on any gap, duplicate, reorder, leftover item, or torn payload. Two payloads:
`narrow` (one `uint64_t`) and `wide` (128 bytes, two 64-byte lines, 15 derived words plus a
checksum, so a consumer that sees a half-written slot fails the checksum). Capacities
{1, 2, 64, 1024, 65536}; capacity 1 and 2 hit the full and empty edges on almost every operation.
`--delay random` injects short spins (about 1 in 64 operations) and yields (about 1 in 4096) on
both sides to vary interleavings.

`ctest` runs a short smoke pass in every CI job, including both TSan jobs. The full plan is
`scripts/run-stress.sh release|tsan <build-dir>`, which logs host facts (OS, CPU model, compiler,
commit) and never the hostname.

**The test was checked against broken rings before being trusted** (mutation testing, run
locally on x86-64, GCC 13.3 and Clang 18.1):

| Mutation | Detected by | Result |
| --- | --- | --- |
| Producer publishes `write_` with relaxed instead of release | Clang TSan, `wide`, capacity 64, 10^5 items | Data race reported on the payload read |
| Producer publishes `write_` before constructing the element | GCC `-O2` Release, `wide`, capacity 64, 5x10^6 items | 3 of 3 runs fail (reorder or torn payload detected) |

The first mutation is invisible to an x86 Release run because x86 stores are not reordered with
other stores (TSO); only TSan or a weakly ordered CPU catches it. That is the reason the plan
requires both TSan and an ARM run.
