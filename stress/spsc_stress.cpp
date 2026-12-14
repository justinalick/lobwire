// Two-thread stress test for lobwire::SpscRing (issue #13).
//
// The producer pushes a strictly increasing sequence; the consumer checks that
// every value is exactly previous + 1. Any gap, duplicate, or reorder fails.
// The "wide" payload spans two 64-byte lines and carries a checksum so a torn
// read (consumer seeing a mix of old and new slot contents) is detected.
//
// Not a benchmark: random delays are injected on purpose to vary
// interleavings, and timing printed here is for progress only.
//
// Usage: lobwire_stress [--items N] [--runs R] [--capacity C|all]
//                       [--payload narrow|wide|all] [--delay none|random|all]
//                       [--seed S]
// Exit status 0 only if every run passed.

#include <lobwire/spsc_ring.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

struct Narrow {
  std::uint64_t seq;
  static Narrow make(std::uint64_t s) noexcept { return Narrow{s}; }
  bool valid() const noexcept { return true; }
};

// 128 bytes: 15 words derived from seq plus a checksum word. Every word is
// written by the producer's constructor and checked by the consumer.
struct alignas(64) Wide {
  std::array<std::uint64_t, 16> w;
  static Wide make(std::uint64_t s) noexcept {
    Wide x;
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < 15; ++i) {
      x.w[i] = s * 0x9E3779B97F4A7C15ull + i;
      sum ^= x.w[i];
    }
    x.w[15] = sum;
    return x;
  }
  std::uint64_t seq_value() const noexcept { return w[0] * 0xF1DE83E19937733Dull; }
  bool valid() const noexcept {
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < 15; ++i) {
      if (w[i] != w[0] + i) return false;
      sum ^= w[i];
    }
    return sum == w[15];
  }
};
static_assert(sizeof(Wide) == 128);
// 0xF1DE83E19937733D is the inverse of the golden-ratio constant mod 2^64,
// so seq_value() recovers seq from w[0].
static_assert(0x9E3779B97F4A7C15ull * 0xF1DE83E19937733Dull == 1);

std::uint64_t seq_of(const Narrow& n) noexcept { return n.seq; }
std::uint64_t seq_of(const Wide& w) noexcept { return w.seq_value(); }

// xorshift64*: cheap per-thread PRNG for delay injection.
struct Rng {
  std::uint64_t s;
  std::uint64_t next() noexcept {
    s ^= s >> 12;
    s ^= s << 25;
    s ^= s >> 27;
    return s * 2685821657736338717ull;
  }
};

// About 1 in 64 operations: spin for 0 to 255 iterations; 1 in 4096: yield.
inline void maybe_delay(Rng& rng, bool enabled) {
  if (!enabled) return;
  const std::uint64_t r = rng.next();
  if ((r & 63) == 0) {
    const unsigned n = static_cast<unsigned>((r >> 8) & 255);
    for (unsigned i = 0; i < n; ++i) {
      std::atomic_signal_fence(std::memory_order_seq_cst);  // keep the loop
    }
  } else if ((r & 4095) == 1) {
    std::this_thread::yield();
  }
}

struct RunResult {
  bool ok = true;
  std::uint64_t received = 0;
  std::uint64_t first_bad_index = 0;
  std::uint64_t expected = 0;
  std::uint64_t got = 0;
  const char* reason = "";
};

template <typename P, std::size_t Cap>
RunResult run_once(std::uint64_t items, bool delays, std::uint64_t seed) {
  // Heap-allocate: the 65536 x 128-byte ring is 8 MiB.
  auto q = std::make_unique<lobwire::SpscRing<P, Cap>>();
  RunResult res;
  std::atomic<bool> stop{false};

  std::thread producer([&] {
    Rng rng{seed * 2 + 1};
    for (std::uint64_t i = 0; i < items && !stop.load(std::memory_order_relaxed);) {
      if (q->try_push(P::make(i))) {
        ++i;
      }
      maybe_delay(rng, delays);
    }
  });

  Rng rng{seed * 2 + 2};
  std::uint64_t expected = 0;
  while (expected < items) {
    P* p = q->front();
    if (p == nullptr) {
      maybe_delay(rng, delays);
      continue;
    }
    const std::uint64_t got = seq_of(*p);
    if (!p->valid()) {
      res = {false, expected, expected, expected, got, "torn or corrupt payload"};
      break;
    }
    if (got != expected) {
      res = {false, expected, expected, expected, got,
             got < expected ? "duplicate or reorder" : "gap"};
      break;
    }
    q->pop();
    ++expected;
    maybe_delay(rng, delays);
  }
  stop.store(true, std::memory_order_relaxed);
  producer.join();
  if (res.ok) {
    res.received = expected;
    // Nothing may be left over or appear after the last item.
    if (q->front() != nullptr) {
      res = {false, expected, expected, expected, seq_of(*q->front()), "extra item after end"};
    }
  }
  return res;
}

struct Options {
  std::uint64_t items = 10'000'000;
  int runs = 1;
  std::vector<std::size_t> capacities{1, 2, 64, 1024, 65536};
  std::vector<std::string> payloads{"narrow", "wide"};
  std::vector<std::string> delays{"none", "random"};
  std::uint64_t seed = 0;
  bool seed_given = false;
};

template <typename P>
RunResult dispatch(std::size_t cap, std::uint64_t items, bool delays, std::uint64_t seed) {
  switch (cap) {
    case 1: return run_once<P, 1>(items, delays, seed);
    case 2: return run_once<P, 2>(items, delays, seed);
    case 64: return run_once<P, 64>(items, delays, seed);
    case 1024: return run_once<P, 1024>(items, delays, seed);
    case 65536: return run_once<P, 65536>(items, delays, seed);
    default: std::fprintf(stderr, "unsupported capacity %zu\n", cap); std::exit(2);
  }
}

[[noreturn]] void usage() {
  std::fprintf(stderr,
               "usage: lobwire_stress [--items N] [--runs R] [--capacity 1|2|64|1024|65536|all]\n"
               "                      [--payload narrow|wide|all] [--delay none|random|all]\n"
               "                      [--seed S]\n");
  std::exit(2);
}

Options parse(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    auto val = [&]() -> std::string {
      if (i + 1 >= argc) usage();
      return argv[++i];
    };
    if (a == "--items") {
      o.items = std::strtoull(val().c_str(), nullptr, 10);
    } else if (a == "--runs") {
      o.runs = std::atoi(val().c_str());
    } else if (a == "--capacity") {
      const std::string v = val();
      // assign(1, x), not = {x}: GCC 13 on AArch64 with ASan+UBSan reports a
      // false -Warray-bounds on the initializer_list copy.
      if (v != "all")
        o.capacities.assign(1, static_cast<std::size_t>(std::strtoull(v.c_str(), nullptr, 10)));
    } else if (a == "--payload") {
      const std::string v = val();
      if (v != "all") o.payloads = {v};
    } else if (a == "--delay") {
      const std::string v = val();
      if (v != "all") o.delays = {v};
    } else if (a == "--seed") {
      o.seed = std::strtoull(val().c_str(), nullptr, 10);
      o.seed_given = true;
    } else {
      usage();
    }
  }
  if (!o.seed_given) {
    o.seed = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
  }
  return o;
}

}  // namespace

int main(int argc, char** argv) {
  const Options o = parse(argc, argv);
  std::printf("lobwire_stress items=%llu runs=%d seed=%llu\n",
              static_cast<unsigned long long>(o.items), o.runs,
              static_cast<unsigned long long>(o.seed));
  int failures = 0;
  int passes = 0;
  std::uint64_t run_seed = o.seed;
  for (const std::string& payload : o.payloads) {
    if (payload != "narrow" && payload != "wide") usage();
    for (const std::string& delay : o.delays) {
      if (delay != "none" && delay != "random") usage();
      for (std::size_t cap : o.capacities) {
        for (int r = 0; r < o.runs; ++r) {
          ++run_seed;
          const auto t0 = std::chrono::steady_clock::now();
          const RunResult res = payload == "narrow"
                                    ? dispatch<Narrow>(cap, o.items, delay == "random", run_seed)
                                    : dispatch<Wide>(cap, o.items, delay == "random", run_seed);
          const double secs =
              std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
          if (res.ok) {
            ++passes;
            std::printf("PASS payload=%s delay=%s capacity=%zu run=%d items=%llu seed=%llu %.2fs\n",
                        payload.c_str(), delay.c_str(), cap, r,
                        static_cast<unsigned long long>(res.received),
                        static_cast<unsigned long long>(run_seed), secs);
          } else {
            ++failures;
            std::printf("FAIL payload=%s delay=%s capacity=%zu run=%d seed=%llu at item %llu: "
                        "%s (expected %llu, got %llu)\n",
                        payload.c_str(), delay.c_str(), cap, r,
                        static_cast<unsigned long long>(run_seed),
                        static_cast<unsigned long long>(res.first_bad_index), res.reason,
                        static_cast<unsigned long long>(res.expected),
                        static_cast<unsigned long long>(res.got));
          }
          std::fflush(stdout);
        }
      }
    }
  }
  std::printf("SUMMARY passes=%d failures=%d\n", passes, failures);
  return failures == 0 ? 0 : 1;
}
