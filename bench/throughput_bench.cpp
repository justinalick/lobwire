// Throughput benchmarks (issue #16): items per second through one producer
// and one consumer thread, for lobwire (64- and 128-byte padding) and both
// baselines, across payload sizes and two capacities.
//
// This measures throughput only. It says nothing about latency; see the
// ping-pong harness for that. Numbers from shared-vCPU machines (including CI
// and the project's dev VM) are development numbers and are not published.
//
// Pinning: set LOBWIRE_BENCH_CPUS=<producer>,<consumer> to pin the two threads
// (Linux only). Without it, the OS schedules them and the result says so in
// the "pinned" counter.

#include "queues.hpp"

#include <benchmark/benchmark.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

namespace {

template <std::size_t Bytes>
struct Payload {
  static_assert(Bytes >= sizeof(std::uint64_t) && Bytes % sizeof(std::uint64_t) == 0);
  std::array<std::uint64_t, Bytes / sizeof(std::uint64_t)> w;
};

struct Pinning {
  int producer = -1;
  int consumer = -1;
};

Pinning pinning_from_env() {
  Pinning p;
  if (const char* s = std::getenv("LOBWIRE_BENCH_CPUS")) {
    char* end = nullptr;
    p.producer = static_cast<int>(std::strtol(s, &end, 10));
    if (end != nullptr && *end == ',') p.consumer = static_cast<int>(std::strtol(end + 1, nullptr, 10));
  }
  return p;
}

bool pin_current_thread(int cpu) {
#if defined(__linux__)
  if (cpu < 0) return false;
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
#else
  (void)cpu;
  return false;
#endif
}

// Items transferred per benchmark iteration. Large enough that thread
// handoff at the start and end of an iteration is noise.
constexpr std::uint64_t kItemsPerIteration = 1u << 20;

template <typename Queue, typename T>
void BM_Throughput(benchmark::State& state) {
  const Pinning pin = pinning_from_env();
  auto q = std::make_unique<Queue>();
  bool pinned = false;

  for (auto _ : state) {
    std::atomic<bool> consumer_ready{false};
    std::uint64_t consumed_sum = 0;
    std::thread consumer([&] {
      pin_current_thread(pin.consumer);
      consumer_ready.store(true, std::memory_order_release);
      std::uint64_t n = 0;
      std::uint64_t sum = 0;
      while (n < kItemsPerIteration) {
        if (q->try_consume([&](const T& v) { sum += v.w[0]; })) ++n;
      }
      consumed_sum = sum;
    });
    pinned = pin_current_thread(pin.producer) && pin.consumer >= 0;
    while (!consumer_ready.load(std::memory_order_acquire)) {
    }

    // The timed region includes starting and joining the consumer thread
    // (tens of microseconds), which is under 1% of an iteration of 2^20
    // items at any plausible rate. Accepted rather than adding PauseTiming,
    // whose own overhead is of the same order.
    T item{};
    for (std::uint64_t i = 0; i < kItemsPerIteration; ++i) {
      item.w[0] = i;
      while (!q->try_push(item)) {
      }
    }
    consumer.join();
    benchmark::DoNotOptimize(consumed_sum);
    if (consumed_sum != kItemsPerIteration * (kItemsPerIteration - 1) / 2) {
      state.SkipWithError("consumer checksum mismatch");
      break;
    }
  }
  state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations() * kItemsPerIteration));
  state.SetBytesProcessed(
      static_cast<std::int64_t>(state.iterations() * kItemsPerIteration * sizeof(T)));
  state.counters["pinned"] = pinned ? 1 : 0;
  state.SetLabel(Queue::name());
}

using lobwire::bench::BoostQueue;
using lobwire::bench::LobwireQueue;
using lobwire::bench::RigtorpQueue;

#define LOBWIRE_REGISTER(BYTES, CAP)                                                         \
  BENCHMARK_TEMPLATE(BM_Throughput, LobwireQueue<Payload<BYTES>, CAP, 64>, Payload<BYTES>)  \
      ->Name("throughput/lobwire_pad64/bytes:" #BYTES "/cap:" #CAP)                         \
      ->UseRealTime()                                                                        \
      ->Unit(benchmark::kMillisecond);                                                       \
  BENCHMARK_TEMPLATE(BM_Throughput, LobwireQueue<Payload<BYTES>, CAP, 128>, Payload<BYTES>) \
      ->Name("throughput/lobwire_pad128/bytes:" #BYTES "/cap:" #CAP)                        \
      ->UseRealTime()                                                                        \
      ->Unit(benchmark::kMillisecond);                                                       \
  BENCHMARK_TEMPLATE(BM_Throughput, RigtorpQueue<Payload<BYTES>, CAP>, Payload<BYTES>)      \
      ->Name("throughput/rigtorp/bytes:" #BYTES "/cap:" #CAP)                               \
      ->UseRealTime()                                                                        \
      ->Unit(benchmark::kMillisecond);                                                       \
  BENCHMARK_TEMPLATE(BM_Throughput, BoostQueue<Payload<BYTES>, CAP>, Payload<BYTES>)        \
      ->Name("throughput/boost/bytes:" #BYTES "/cap:" #CAP)                                 \
      ->UseRealTime()                                                                        \
      ->Unit(benchmark::kMillisecond)

LOBWIRE_REGISTER(8, 1024);
LOBWIRE_REGISTER(64, 1024);
LOBWIRE_REGISTER(256, 1024);
LOBWIRE_REGISTER(8, 65536);
LOBWIRE_REGISTER(64, 65536);

}  // namespace

BENCHMARK_MAIN();
