#pragma once

// EXPERIMENT (v0.1.1, issue: x86 latency gap vs rigtorp). Not part of the
// library API. Identical to lobwire::SpscRing except for one change: each side
// keeps a private copy of its own index on its private cache line, so the
// hot path never loads from the shared index line it publishes to. The shared
// atomics become store-only for their owner. This is the layout rigtorp
// SPSCQueue v2.0.1 uses (writer_.writeIdx / reader_.readIdx).
//
// Hypothesis under test: lobwire's relaxed load of its own index from the
// shared line (write_ in try_emplace, read_ in front() and pop()) costs a
// coherence round trip on x86 when the other core has the line. If this
// variant closes the gap on the metal box, the change moves into SpscRing;
// if it does not, the hypothesis is refuted and published as such.
//
// HOT PATH: no allocation, no locks, no exceptions.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace lobwire::bench {

template <typename T, std::size_t Capacity, std::size_t PadBytes = 64>
  requires(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0 && PadBytes >= 64)
class SpscRingPrivIdx {
 public:
  SpscRingPrivIdx() = default;
  SpscRingPrivIdx(const SpscRingPrivIdx&) = delete;
  SpscRingPrivIdx& operator=(const SpscRingPrivIdx&) = delete;

  // Must not run concurrently with either side (same contract as SpscRing).
  ~SpscRingPrivIdx() {
    for (std::uint64_t r = cons_.read; r != prod_.write; ++r) std::destroy_at(slot(r));
  }

  [[nodiscard]] bool try_push(const T& v) noexcept(std::is_nothrow_copy_constructible_v<T>) {
    // Private copy: only this thread writes prod_.write, plain load is enough.
    const std::uint64_t w = prod_.write;
    if (w - prod_.read_cache == Capacity) {
      // acquire: pairs with the consumer's release store in pop(); same
      // argument as SpscRing::try_emplace (slot reuse after destruction).
      prod_.read_cache = read_.load(std::memory_order_acquire);
      if (w - prod_.read_cache == Capacity) return false;
    }
    ::new (static_cast<void*>(slot(w))) T(v);
    prod_.write = w + 1;
    // release: publishes the element constructed above; pairs with the
    // consumer's acquire load of write_ in front().
    write_.store(w + 1, std::memory_order_release);
    return true;
  }

  [[nodiscard]] T* front() noexcept {
    const std::uint64_t r = cons_.read;
    if (r == cons_.write_cache) {
      // acquire: pairs with the producer's release store in try_push.
      cons_.write_cache = write_.load(std::memory_order_acquire);
      if (r == cons_.write_cache) return nullptr;
    }
    return slot(r);
  }

  // Precondition: front() returned non-null since the last pop().
  void pop() noexcept {
    const std::uint64_t r = cons_.read;
    std::destroy_at(slot(r));
    cons_.read = r + 1;
    // release: orders our read and destruction of the element before the
    // producer's reuse of the slot; pairs with the acquire in try_push.
    read_.store(r + 1, std::memory_order_release);
  }

 private:
  struct Slot {
    alignas(T) std::byte bytes[sizeof(T)];
  };
  T* slot(std::uint64_t i) noexcept {
    return std::launder(reinterpret_cast<T*>(slots_[i & (Capacity - 1)].bytes));
  }

  struct ProducerPrivate {
    std::uint64_t write = 0;
    std::uint64_t read_cache = 0;
  };
  struct ConsumerPrivate {
    std::uint64_t read = 0;
    std::uint64_t write_cache = 0;
  };

  // Same four-block layout as SpscRing; the private blocks now also hold the
  // owner's index.
  alignas(PadBytes) std::atomic<std::uint64_t> write_{0};  // producer -> consumer
  alignas(PadBytes) ProducerPrivate prod_;
  alignas(PadBytes) std::atomic<std::uint64_t> read_{0};  // consumer -> producer
  alignas(PadBytes) ConsumerPrivate cons_;
  alignas(PadBytes) Slot slots_[Capacity];
};

}  // namespace lobwire::bench
