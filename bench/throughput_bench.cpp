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
#include <chrono>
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

template <std::size_t Bytes> struct Payload {
  static_assert(Bytes >= sizeof(std::uint64_t) && Bytes % sizeof(std::uint64_t) == 0);
  std::array<std::uint64_t, Bytes / sizeof(std::uint64_t)> w;
};

struct Pinning {
  int producer = -1;
  int consumer = -1;
};

Pinning pinning_from_env() {
  Pinning p;
  if (const char *s = std::getenv("LOBWIRE_BENCH_CPUS")) {
    char *end = nullptr;
    p.producer = static_cast<int>(std::strtol(s, &end, 10));
    if (end != nullptr && *end == ',')
      p.consumer = static_cast<int>(std::strtol(end + 1, nullptr, 10));
  }
  return p;
}

bool pin_current_thread(int cpu) {
#if defined(__linux__)
  if (cpu < 0)
    return false;
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
#else
  (void)cpu;
  return false;
#endif
}

// Items transferred per benchmark iteration.
constexpr std::uint64_t kItemsPerIteration = 1u << 20;

// The consumer thread lives for the whole benchmark, not one iteration.
//
// An earlier version started and joined a consumer thread inside every timed
// iteration. On the bare-metal boxes (isolcpus + nohz_full on the measured
// cores) that put thread creation, migration onto the isolated core, and the
// join wakeup inside the timed region. The pad64 and pad128 medians came out
// identical to four digits with 0.01% spread, each 2^20-item iteration taking
// almost exactly a whole number of milliseconds: consistent with a
// tick-quantized wait (unconfirmed), not with the queue. Now the timed region
// is only the transfer: the producer reads the clock, releases the consumer
// through `go`, pushes every item, and reads the clock again once the
// consumer has published `done` for that round.
//
// Ordering: `go` is stored with release and loaded with acquire, so the
// consumer sees the round number (nothing else needs to be published; the queue
// carries its own synchronization). `done` is stored with release after the
// consumer writes `sum`, and loaded with acquire before the producer reads
// `sum`, so the checksum read is ordered after the write. Both threads spin;
// this benchmark is meant for two dedicated cores.
template <typename Queue, typename T> void BM_Throughput(benchmark::State &state) {
  const Pinning pin = pinning_from_env();
  auto q = std::make_unique<Queue>();
  const bool pinned = pin_current_thread(pin.producer) && pin.consumer >= 0;

  constexpr std::uint64_t kStop = ~std::uint64_t{0};
  std::atomic<std::uint64_t> go{0};
  std::atomic<std::uint64_t> done{0};
  std::uint64_t sum = 0; // written by the consumer, published by `done`

  std::thread consumer([&] {
    pin_current_thread(pin.consumer);
    std::uint64_t round = 0;
    for (;;) {
      std::uint64_t g;
      while ((g = go.load(std::memory_order_acquire)) == round) {
      }
      if (g == kStop)
        return;
      round = g;
      std::uint64_t n = 0;
      std::uint64_t s = 0;
      while (n < kItemsPerIteration) {
        if (q->try_consume([&](const T &v) { s += v.w[0]; }))
          ++n;
      }
      sum = s;
      done.store(round, std::memory_order_release);
    }
  });

  std::uint64_t round = 0;
  T item{};
  for (auto _ : state) {
    ++round;
    const auto t0 = std::chrono::steady_clock::now();
    go.store(round, std::memory_order_release);
    for (std::uint64_t i = 0; i < kItemsPerIteration; ++i) {
      item.w[0] = i;
      while (!q->try_push(item)) {
      }
    }
    while (done.load(std::memory_order_acquire) != round) {
    }
    const auto t1 = std::chrono::steady_clock::now();
    state.SetIterationTime(std::chrono::duration<double>(t1 - t0).count());
    benchmark::DoNotOptimize(sum);
    if (sum != kItemsPerIteration * (kItemsPerIteration - 1) / 2) {
      state.SkipWithError("consumer checksum mismatch");
      break;
    }
  }
  go.store(kStop, std::memory_order_release);
  consumer.join();

  state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations() * kItemsPerIteration));
  state.SetBytesProcessed(
      static_cast<std::int64_t>(state.iterations() * kItemsPerIteration * sizeof(T)));
  state.counters["pinned"] = pinned ? 1 : 0;
  state.SetLabel(Queue::name());
}

using lobwire::bench::BoostQueue;
using lobwire::bench::LobwireQueue;
using lobwire::bench::RigtorpQueue;

#define LOBWIRE_REGISTER(BYTES, CAP)                                                               \
  BENCHMARK_TEMPLATE(BM_Throughput, LobwireQueue<Payload<BYTES>, CAP, 64>, Payload<BYTES>)         \
      ->Name("throughput/lobwire_pad64/bytes:" #BYTES "/cap:" #CAP)                                \
      ->UseManualTime()                                                                            \
      ->Unit(benchmark::kMillisecond);                                                             \
  BENCHMARK_TEMPLATE(BM_Throughput, LobwireQueue<Payload<BYTES>, CAP, 128>, Payload<BYTES>)        \
      ->Name("throughput/lobwire_pad128/bytes:" #BYTES "/cap:" #CAP)                               \
      ->UseManualTime()                                                                            \
      ->Unit(benchmark::kMillisecond);                                                             \
  BENCHMARK_TEMPLATE(BM_Throughput, RigtorpQueue<Payload<BYTES>, CAP>, Payload<BYTES>)             \
      ->Name("throughput/rigtorp/bytes:" #BYTES "/cap:" #CAP)                                      \
      ->UseManualTime()                                                                            \
      ->Unit(benchmark::kMillisecond);                                                             \
  BENCHMARK_TEMPLATE(BM_Throughput, BoostQueue<Payload<BYTES>, CAP>, Payload<BYTES>)               \
      ->Name("throughput/boost/bytes:" #BYTES "/cap:" #CAP)                                        \
      ->UseManualTime()                                                                            \
      ->Unit(benchmark::kMillisecond)

LOBWIRE_REGISTER(8, 1024);
LOBWIRE_REGISTER(64, 1024);
LOBWIRE_REGISTER(256, 1024);
LOBWIRE_REGISTER(8, 65536);
LOBWIRE_REGISTER(64, 65536);

} // namespace

BENCHMARK_MAIN();
