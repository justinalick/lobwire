#pragma once

// Uniform adapters over lobwire::SpscRing and the two v0.1 baselines, so the
// throughput benchmarks and the latency harness drive every queue through the
// same two calls:
//
//   bool try_push(const T&)              producer
//   bool try_consume(F&& f)              consumer: calls f on the oldest
//                                        element, then removes it
//
// f must accept `const T&`: rigtorp and lobwire pass an lvalue, newer Boost
// releases pass an rvalue (Boost 1.83 passes an lvalue).
//
// Each adapter maps try_consume to the queue's own cheapest consume path, so
// no baseline pays for an emulated API:
//   lobwire  front() + f + pop()
//   rigtorp  try_consume(f)              (native, v2.0.1)
//   boost    consume_one(f)              (native)
//
// Usable capacity is the same N for all three; both baselines allocate one
// extra slack slot internally to tell full from empty, lobwire does not.

#include <lobwire/spsc_ring.hpp>

#include "spsc_ring_prividx.hpp"

#include <boost/lockfree/spsc_queue.hpp>
#include <boost/version.hpp>
#include <rigtorp/SPSCQueue.h>

#include <cstddef>
#include <string>
#include <utility>

namespace lobwire::bench {

template <typename T, std::size_t N, std::size_t Pad>
class LobwireQueue {
 public:
  static std::string name() { return "lobwire/pad" + std::to_string(Pad); }
  bool try_push(const T& v) noexcept { return q_.try_push(v); }
  template <typename F>
  bool try_consume(F&& f) noexcept {
    T* p = q_.front();
    if (p == nullptr) return false;
    std::forward<F>(f)(*p);
    q_.pop();
    return true;
  }

 private:
  SpscRing<T, N, Pad> q_;
};

// v0.1.1 experiment: SpscRing with private own-index copies. Same consume
// path as LobwireQueue.
template <typename T, std::size_t N, std::size_t Pad = 64>
class LobwirePrivIdxQueue {
 public:
  static std::string name() { return "lobwire-prividx/pad" + std::to_string(Pad); }
  bool try_push(const T& v) noexcept { return q_.try_push(v); }
  template <typename F>
  bool try_consume(F&& f) noexcept {
    T* p = q_.front();
    if (p == nullptr) return false;
    std::forward<F>(f)(*p);
    q_.pop();
    return true;
  }

 private:
  SpscRingPrivIdx<T, N, Pad> q_;
};

template <typename T, std::size_t N>
class RigtorpQueue {
 public:
  static std::string name() { return "rigtorp-2.0.1"; }
  RigtorpQueue() : q_(N) {}
  bool try_push(const T& v) noexcept { return q_.try_push(v); }
  template <typename F>
  bool try_consume(F&& f) noexcept {
    return q_.try_consume(std::forward<F>(f));
  }

 private:
  rigtorp::SPSCQueue<T> q_;
};

template <typename T, std::size_t N>
class BoostQueue {
 public:
  static std::string name() { return "boost-" + std::string(BOOST_LIB_VERSION); }
  bool try_push(const T& v) noexcept { return q_.push(v); }
  template <typename F>
  bool try_consume(F&& f) noexcept {
    return q_.consume_one(std::forward<F>(f));
  }

 private:
  boost::lockfree::spsc_queue<T, boost::lockfree::capacity<N>> q_;
};

}  // namespace lobwire::bench
