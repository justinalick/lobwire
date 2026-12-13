#pragma once

// lobwire::SpscRing: bounded, lock-free, single-producer single-consumer ring.
//
// Design rationale for every decision in this file is in docs/SPSC_DESIGN.md.
// Every atomic operation below carries a comment naming its memory order and
// why that order is sufficient and a weaker one is not.
//
// Threading contract:
//   * Exactly one thread (the producer) calls try_push / try_emplace.
//   * Exactly one thread (the consumer) calls front / pop / try_pop.
//   * The producer and consumer may be the same thread.
//   * Construction and destruction must not run concurrently with either side.
//   * empty() and size_approx() may be called from either side; the answer is
//     a snapshot that may be stale by the time it is used.
// Breaking the contract (two producers, two consumers) is a data race and
// therefore undefined behavior. The ring does not detect it.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace lobwire {

// Default padding between independently written fields, in bytes: 128 on
// x86-64, 64 elsewhere.
//
// It is hardcoded per architecture rather than taken from
// std::hardware_destructive_interference_size because that constant is an ABI
// hazard (GCC warns that its value can change with -mtune) and because the
// right value is a property of the measured machine, not of the compiler.
//
// x86-64, 128: the L1 line is 64 bytes, but Intel's L2 spatial (adjacent-line)
// prefetcher fetches lines in 128-byte aligned pairs. At 64-byte spacing the
// producer's private block shares a pair with the index the consumer polls.
// Measured on a Xeon 8488C (docs/v0.1-results.md, v0.1.1): with 128 the
// ping-pong p99 at 64-byte payloads fell from 872 to 712 ns and
// memory-ordering machine clears per round trip from 2.69 to 1.73.
//
// Everything else, 64: the AArch64 machine measured for v0.1 (Graviton4) was
// even with rigtorp at 64, and 128 has not been measured there. The project
// started from "hardcode 64"; it changes per architecture only on a
// measurement.
#if defined(__x86_64__) || defined(_M_X64)
inline constexpr std::size_t kDefaultPadBytes = 128;
#else
inline constexpr std::size_t kDefaultPadBytes = 64;
#endif

// Capacity must be a nonzero power of two, so the slot index is (counter & mask)
// instead of (counter % Capacity), and so index arithmetic stays correct when
// the 64-bit counters wrap (2^64 is a multiple of Capacity).
template <std::size_t N>
concept SpscRingCapacity = N >= 1 && (N & (N - 1)) == 0;

// Padding must be a power of two (it is an alignment) and at least as large as
// the index type, otherwise it cannot separate two indices.
template <std::size_t P>
concept SpscRingPadding = P >= sizeof(std::uint64_t) && (P & (P - 1)) == 0;

// Tag for the test-only constructor that starts both counters at an arbitrary
// value, used to exercise counter wraparound near UINT64_MAX.
struct spsc_start_index_t {
  explicit spsc_start_index_t() = default;
};
inline constexpr spsc_start_index_t spsc_start_index{};

template <typename T, std::size_t Capacity, std::size_t PadBytes = kDefaultPadBytes>
  requires SpscRingCapacity<Capacity> && SpscRingPadding<PadBytes>
class SpscRing {
  // pop() and the destructor destroy elements and cannot report failure.
  static_assert(std::is_nothrow_destructible_v<T>, "T must be nothrow destructible");
  static_assert(std::is_object_v<T> && !std::is_const_v<T> && !std::is_volatile_v<T>,
                "T must be a non-const, non-volatile object type");

 public:
  using value_type = T;
  using size_type = std::size_t;

  SpscRing() noexcept = default;

  // Test-only: start both counters at `start` (ring empty). Lets a test reach
  // the 2^64 wrap in a few operations instead of 2^64 of them.
  SpscRing(spsc_start_index_t, std::uint64_t start) noexcept
      : write_(start),
        write_own_(start),
        read_cache_(start),
        read_(start),
        read_own_(start),
        write_cache_(start) {}

  SpscRing(const SpscRing&) = delete;
  SpscRing& operator=(const SpscRing&) = delete;
  SpscRing(SpscRing&&) = delete;
  SpscRing& operator=(SpscRing&&) = delete;

  // Destroys every element still in the ring. Must not run concurrently with
  // either side: the caller must have joined or otherwise synchronized with
  // both threads, which is what makes the relaxed loads below sufficient.
  ~SpscRing() {
    // relaxed: the contract above already gives happens-before from both
    // threads' last operations to this destructor, so no ordering is needed
    // from these loads themselves.
    std::uint64_t r = read_.load(std::memory_order_relaxed);
    const std::uint64_t w = write_.load(std::memory_order_relaxed);
    for (; r != w; ++r) {
      std::destroy_at(slot(r));
    }
  }

  static constexpr size_type capacity() noexcept { return Capacity; }

  // ---------------------------------------------------------------------------
  // Producer side. HOT PATH: no allocation, no locks, no exceptions thrown by
  // the ring itself. try_emplace propagates an exception from T's constructor
  // only if T's constructor can throw; in that case the ring is unchanged.
  // ---------------------------------------------------------------------------

  template <typename... Args>
    requires std::is_constructible_v<T, Args&&...>
  [[nodiscard]] bool try_emplace(Args&&... args) noexcept(
      std::is_nothrow_constructible_v<T, Args&&...>) {
    // Private copy of write_: plain, because only this thread reads or writes
    // it. Loading write_ itself (relaxed would be enough) would touch the line
    // the consumer polls; see "Private own index" in docs/SPSC_DESIGN.md.
    const std::uint64_t w = write_own_;

    // Unsigned subtraction is exact modulo 2^64, and 0 <= w - r <= Capacity
    // always holds, so this is the true occupancy even across counter wrap.
    if (w - read_cache_ == Capacity) {
      // acquire: pairs with the consumer's release store to read_ in pop().
      // Everything the consumer did before that store, in particular reading
      // and destroying the element in slot (w & mask), happens-before the
      // placement new below that reuses the slot. With relaxed, the
      // construction could race with the consumer's last access to the old
      // element (a write-after-read data race on the slot).
      read_cache_ = read_.load(std::memory_order_acquire);
      if (w - read_cache_ == Capacity) {
        return false;
      }
    }
    // A stale read_cache_ is always conservative: read_ only grows, so the
    // cached value under-reports free space and can cause a spurious "full"
    // only before the reload above, never a false "has space".

    ::new (static_cast<void*>(slot(w))) T(std::forward<Args>(args)...);

    // release: publishes the element constructed above. Pairs with the
    // consumer's acquire load of write_ in front(). Every write made while
    // constructing the element happens-before the consumer reads it. With
    // relaxed, the consumer could observe the new index and then read a
    // partially constructed element.
    write_.store(w + 1, std::memory_order_release);
    write_own_ = w + 1;
    return true;
  }

  [[nodiscard]] bool try_push(const T& v) noexcept(std::is_nothrow_copy_constructible_v<T>)
    requires std::is_copy_constructible_v<T>
  {
    return try_emplace(v);
  }

  [[nodiscard]] bool try_push(T&& v) noexcept(std::is_nothrow_move_constructible_v<T>)
    requires std::is_move_constructible_v<T>
  {
    return try_emplace(std::move(v));
  }

  // ---------------------------------------------------------------------------
  // Consumer side. HOT PATH: no allocation, no locks, no exceptions.
  // ---------------------------------------------------------------------------

  // Pointer to the oldest element, or nullptr if the ring is empty. The element
  // stays valid and in place until pop(). Lets the consumer read in place with
  // no copy.
  [[nodiscard]] T* front() noexcept {
    // Private copy of read_; see the matching comment in try_emplace.
    const std::uint64_t r = read_own_;
    if (r == write_cache_) {
      // acquire: pairs with the producer's release store to write_ in
      // try_emplace, making the element's construction happen-before our read
      // of it. A stale write_cache_ is conservative: write_ only grows, so the
      // cache can only make the ring look emptier than it is.
      write_cache_ = write_.load(std::memory_order_acquire);
      if (r == write_cache_) {
        return nullptr;
      }
    }
    return slot(r);
  }

  // Destroys the oldest element and frees its slot.
  // Precondition: front() returned non-null since the last pop() (the ring is
  // not empty). Not checked: checking would cost an acquire load on every pop.
  // Violating it is undefined behavior.
  void pop() noexcept {
    // Private copy of read_, as in front().
    const std::uint64_t r = read_own_;
    std::destroy_at(slot(r));
    // release: publishes "slot r is free" and orders our read and destruction
    // of the element before the producer's reuse of the slot. Pairs with the
    // producer's acquire load of read_ in try_emplace. With relaxed, the
    // producer could construct a new element into the slot while our
    // destructor (or the caller's reads through front()) is still running.
    read_.store(r + 1, std::memory_order_release);
    read_own_ = r + 1;
  }

  // Moves the oldest element into `out` and pops it. Returns false if empty.
  [[nodiscard]] bool try_pop(T& out) noexcept(std::is_nothrow_move_assignable_v<T>)
    requires std::is_move_assignable_v<T>
  {
    T* p = front();
    if (p == nullptr) {
      return false;
    }
    out = std::move(*p);
    pop();
    return true;
  }

  // ---------------------------------------------------------------------------
  // Observers, callable from either side. Results are snapshots.
  // ---------------------------------------------------------------------------

  [[nodiscard]] bool empty() const noexcept { return size_approx() == 0; }

  [[nodiscard]] size_type size_approx() const noexcept {
    // The result is advisory: it orders no element access (front() does its
    // own acquire), so the only requirement is w >= r, i.e. no wrapped,
    // enormous result.
    //
    // acquire on read_: the consumer stored r only after it had acquire-loaded
    // some w' >= r from write_. Synchronizing with that release store makes
    // the consumer's load of w' happen-before our load of write_ below, so by
    // read-read coherence we see a value no older than w'. Hence w >= r. With
    // relaxed here, a third thread could see a new read_ and an old write_.
    const std::uint64_t r = read_.load(std::memory_order_acquire);
    // relaxed: the value is advisory and the bound w >= r comes from the
    // acquire above, not from this load.
    const std::uint64_t w = write_.load(std::memory_order_relaxed);
    const std::uint64_t n = w - r;
    // A size observed from a third thread can transiently exceed Capacity if
    // the consumer advanced between the two loads and the producer then
    // filled the gap; clamp it.
    return n > Capacity ? Capacity : static_cast<size_type>(n);
  }

 private:
  static constexpr std::uint64_t kMask = Capacity - 1;

  // Uninitialized, suitably aligned storage for one T. Elements are created
  // with placement new and destroyed with std::destroy_at; see the slot
  // storage section of docs/SPSC_DESIGN.md.
  struct Slot {
    alignas(T) std::byte bytes[sizeof(T)];
  };

  T* slot(std::uint64_t i) noexcept {
    // std::launder: the storage is reused for a sequence of distinct T objects
    // over its lifetime. Laundering the pointer obtained from the byte array
    // is the standard-sanctioned way to get a pointer to the object currently
    // living there (P0593 / [ptr.launder]).
    return std::launder(reinterpret_cast<T*>(slots_[i & kMask].bytes));
  }

  // Each group below is written by one thread only and is placed on its own
  // PadBytes-aligned block so a write by one side never invalidates a line the
  // other side is reading for an unrelated reason (false sharing).
  //
  // write_ and read_ are true sharing: the other side must read them. On the
  // fast path each is store-only for its owner, which reads its private copy
  // instead. The private blocks are kept off the index lines so a remote side
  // polling an index never steals the line holding the local side's state.

  // Written by producer, read by consumer.
  alignas(PadBytes) std::atomic<std::uint64_t> write_{0};
  // Producer-private: own copy of write_, cached copy of read_.
  alignas(PadBytes) std::uint64_t write_own_{0};
  std::uint64_t read_cache_{0};
  // Written by consumer, read by producer.
  alignas(PadBytes) std::atomic<std::uint64_t> read_{0};
  // Consumer-private: own copy of read_, cached copy of write_.
  alignas(PadBytes) std::uint64_t read_own_{0};
  std::uint64_t write_cache_{0};
  // Slot array starts on its own block so slot 0 does not share a line with
  // the consumer-private block. Trailing padding to a multiple of PadBytes comes from the
  // member alignment, which keeps the last slot off whatever follows the ring.
  alignas(PadBytes) Slot slots_[Capacity];

  static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
                "64-bit atomics must be lock-free on the target");
};

}  // namespace lobwire
