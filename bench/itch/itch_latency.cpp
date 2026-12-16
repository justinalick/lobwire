// Per-message parse latency: lobwire's ITCH replay versus bbalouki/itchcpp's
// eager parser, one BinaryFILE frame at a time, recorded in HdrHistogram.
// Same method as bench/binance/sbe_latency.cpp (v0.3); helpers are copied,
// not shared, to leave that harness untouched.
//
// What one sample is: the time to replay one length-prefixed message with
// each parser (lobwire::itch::replay on the 2 + N byte span; itch::Parser::
// parse on the same span with a prebuilt callback), with every field
// materialized behind a compiler barrier (the "All" workload of
// itch_bench.cpp). Read with the cycle counter from bench/latency/clock.hpp
// immediately before and after. The counter overhead is measured and
// printed, not subtracted.
//
// Method:
//   - Every message is first replayed by both parsers and the counts
//     compared (the field check is lobwire_itch_check); the run aborts on a
//     difference.
//   - One warmup pass is discarded. Each measured pass visits messages in
//     file order; per message both parsers run back to back, and which goes
//     first alternates by pass.
//   - Every sample is recorded; nothing is dropped.
//
// Coordinated omission: service time of a synchronous call in a closed loop,
// with no arrival schedule and no queue, so no waiting is hidden. Queueing
// under a real arrival process is a pipeline property, measured in v0.5.
//
// A parse takes a few nanoseconds, less than one counter read, so the
// printed counter overhead dominates these numbers. Compare the two parsers
// with each other, and read throughput (itch_bench) for the cost itself.
//
// Corpus: LOBWIRE_ITCH_FILE as in itch_bench.cpp, else the committed
// fixtures. --max-messages caps how many messages are timed (default 10^6).
//
// Usage: lobwire_itch_latency [--passes N] [--cpu K] [--out DIR]
//                             [--max-messages M] [--dev]

#include "support/itch_fixtures.hpp"
#include "../latency/clock.hpp"

#include <lobwire/itch/itch.hpp>

#include <itch/parser.hpp>

#include <hdr/hdr_histogram.h>

#include <sys/utsname.h>
#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#ifndef LOBWIRE_CXX_FLAGS
#define LOBWIRE_CXX_FLAGS "unknown"
#endif

namespace {

namespace li = lobwire::itch;
namespace fx = lobwire::itch::fixtures;
namespace lat = lobwire::latency;

struct Options {
  int passes = 20;
  int cpu = -1;
  std::uint64_t max_messages = 1'000'000;
  std::string out;
  bool dev = false;
};

Options parse_args(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "%s needs a value\n", a.c_str());
        std::exit(1);
      }
      return argv[++i];
    };
    if (a == "--passes") {
      o.passes = std::atoi(next().c_str());
    } else if (a == "--cpu") {
      o.cpu = std::atoi(next().c_str());
    } else if (a == "--out") {
      o.out = next();
    } else if (a == "--max-messages") {
      o.max_messages = std::strtoull(next().c_str(), nullptr, 10);
    } else if (a == "--dev") {
      o.dev = true;
    } else {
      std::fprintf(stderr, "unknown argument %s\n", a.c_str());
      std::exit(1);
    }
  }
  if (o.passes < 1) o.passes = 1;
  return o;
}

std::string cpu_model() {
  if (FILE* f = std::fopen("/proc/cpuinfo", "r")) {
    char line[512];
    while (std::fgets(line, sizeof(line), f)) {
      if (std::strncmp(line, "model name", 10) == 0) {
        std::fclose(f);
        const char* c = std::strchr(line, ':');
        std::string s = c ? c + 2 : line;
        if (!s.empty() && s.back() == '\n') s.pop_back();
        return s;
      }
    }
    std::fclose(f);
  }
  return "unknown";
}

bool pin(int cpu) {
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

// Makes every field of x observable: its address escapes and the memory
// clobber forces all pending stores to it. No copy: copying the struct reads
// back freshly written narrow fields with wide loads, which stalls on failed
// store-to-load forwarding and measures the copy, not the parser
// (docs/v0.4-results.md, Finding 6).
template <class T>
inline void escape(const T& x) noexcept {
  asm volatile("" : : "r"(&x) : "memory");
}

std::vector<std::byte> load(std::string& name) {
  const char* path = std::getenv("LOBWIRE_ITCH_FILE");
  if (path == nullptr || *path == '\0') {
    name = "fixtures/itch (synthetic)";
    return fx::to_binaryfile(fx::load_messages(LOBWIRE_FIXTURE_DIR "/itch"), false);
  }
  name = path;
  std::uint64_t cap = 1ull << 30;
  if (const char* m = std::getenv("LOBWIRE_ITCH_MAX_BYTES")) cap = std::strtoull(m, nullptr, 10);
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "cannot open %s\n", path);
    std::exit(2);
  }
  std::vector<std::byte> b(cap);
  in.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(cap));
  b.resize(static_cast<std::size_t>(in.gcount()));
  return b;
}

constexpr const char* kParserName[2] = {"lobwire", "itchcpp"};

}  // namespace

int main(int argc, char** argv) {
  const Options o = parse_args(argc, argv);
  std::string corpus_name;
  const std::vector<std::byte> file = load(corpus_name);

  // Message spans (prefix included), up to max_messages, and their types.
  std::vector<std::span<const std::byte>> frames;
  std::vector<unsigned char> type;
  for (std::size_t pos = 0; pos + 2 <= file.size() && frames.size() < o.max_messages;) {
    const std::size_t len =
        (std::to_integer<std::size_t>(file[pos]) << 8) | std::to_integer<std::size_t>(file[pos + 1]);
    if (len == 0 || pos + 2 + len > file.size()) break;
    frames.emplace_back(file.data() + pos, 2 + len);
    type.push_back(std::to_integer<unsigned char>(file[pos + 2]));
    pos += 2 + len;
  }

  ::itch::Parser parser;
  std::uint64_t ref_n = 0;
  const ::itch::MessageCallback cb = [&ref_n](const ::itch::Message& m) {
    escape(m);
    ++ref_n;
  };
  auto run_lobwire = [](std::span<const std::byte> f) {
    return li::replay(f, [](const auto& m) { escape(m); })
        .messages;
  };

  for (std::size_t i = 0; i < frames.size(); ++i) {
    ref_n = 0;
    parser.parse(frames[i], cb);
    if (run_lobwire(frames[i]) != 1 || ref_n != 1) {
      std::fprintf(stderr, "message %zu (type %c): parsers disagree on acceptance: aborting\n", i, type[i]);
      return 2;
    }
  }

  std::vector<std::string> not_publishable;
  const bool pinned = pin(o.cpu);
  if (!pinned) not_publishable.push_back("thread not pinned (--cpu)");
  if (!lat::invariant_counter()) not_publishable.push_back("cycle counter not invariant");
  if (lat::running_under_hypervisor()) not_publishable.push_back("hypervisor flag set");
  if (!not_publishable.empty() && !o.dev) {
    std::fprintf(stderr, "refusing to run: %s. Pass --dev for a run that will not be published.\n",
                 not_publishable.front().c_str());
    return 1;
  }

  const lat::Calibration cal = lat::calibrate();
  auto to_ns = [&](std::uint64_t t) {
    const auto ns = static_cast<std::int64_t>(std::llround(static_cast<double>(t) / cal.ticks_per_ns));
    return ns < 1 ? std::int64_t{1} : ns;
  };

  hdr_histogram* overhead = nullptr;
  hdr_init(1, 10'000'000'000LL, 3, &overhead);
  for (int i = 0; i < 100000; ++i) {
    const std::uint64_t t0 = lat::ticks();
    const std::uint64_t t1 = lat::ticks();
    hdr_record_value(overhead, to_ns(t1 - t0));
  }

  // [parser][slot]: slot 0 is every message, slot 1 + byte is that type.
  std::array<std::array<hdr_histogram*, 257>, 2> hist{};
  for (auto& per : hist) {
    for (auto*& h : per) {
      if (hdr_init(1, 10'000'000'000LL, 3, &h) != 0) std::abort();
    }
  }

  auto time_one = [&](int p, std::size_t i) -> std::uint64_t {
    std::uint64_t t0 = 0;
    std::uint64_t t1 = 0;
    if (p == 0) {
      t0 = lat::ticks();
      const std::uint64_t n = run_lobwire(frames[i]);
      t1 = lat::ticks();
      if (n != 1) std::abort();
    } else {
      ref_n = 0;
      t0 = lat::ticks();
      parser.parse(frames[i], cb);
      t1 = lat::ticks();
      if (ref_n != 1) std::abort();
    }
    return t1 - t0;
  };

  for (int pass = -1; pass < o.passes; ++pass) {
    const int first = pass < 0 ? 0 : pass % 2;
    for (std::size_t i = 0; i < frames.size(); ++i) {
      const std::uint64_t d0 = time_one(first, i);
      const std::uint64_t d1 = time_one(1 - first, i);
      if (pass < 0) continue;
      const std::size_t slot = 1 + type[i];
      hdr_record_value(hist[static_cast<std::size_t>(first)][0], to_ns(d0));
      hdr_record_value(hist[static_cast<std::size_t>(first)][slot], to_ns(d0));
      hdr_record_value(hist[static_cast<std::size_t>(1 - first)][0], to_ns(d1));
      hdr_record_value(hist[static_cast<std::size_t>(1 - first)][slot], to_ns(d1));
    }
  }

  utsname u{};
  uname(&u);
  std::printf("lobwire itch_latency\n");
  std::printf("cpu: %s\n", cpu_model().c_str());
  std::printf("os: %s %s %s\n", u.sysname, u.release, u.machine);
#if defined(__clang__)
  std::printf("compiler: clang %s\n", __clang_version__);
#elif defined(__GNUC__)
  std::printf("compiler: gcc %s\n", __VERSION__);
#endif
  std::printf("flags: %s\n", LOBWIRE_CXX_FLAGS);
  std::printf("baseline: bbalouki/itchcpp v1.6.4 (23f8828), eager Parser\n");
  std::printf("counter: %s, ticks_per_ns %.4f, invariant %s\n", lat::counter_name(), cal.ticks_per_ns,
              lat::invariant_counter() ? "yes" : "no");
  std::printf("pinned: %s\n", pinned ? std::to_string(o.cpu).c_str() : "no");
  std::printf("corpus: %s (%zu messages timed)\n", corpus_name.c_str(), frames.size());
  std::printf("passes: %d measured, 1 warmup discarded\n", o.passes);
  std::printf("counter_overhead_ns: p50 %lld, p99 %lld, max %lld (included in every sample)\n",
              static_cast<long long>(hdr_value_at_percentile(overhead, 50)),
              static_cast<long long>(hdr_value_at_percentile(overhead, 99)),
              static_cast<long long>(hdr_max(overhead)));
  if (!not_publishable.empty()) {
    std::printf("NOT PUBLISHABLE:");
    for (const auto& r : not_publishable) std::printf(" [%s]", r.c_str());
    std::printf("\n");
  }
  std::printf("\n%-4s %-8s %12s %8s %8s %8s %8s %10s\n", "type", "parser", "samples", "p50", "p99", "p99.9",
              "p99.99", "max");
  for (std::size_t slot = 0; slot < 257; ++slot) {
    for (int p = 0; p < 2; ++p) {
      hdr_histogram* h = hist[static_cast<std::size_t>(p)][slot];
      if (h->total_count == 0) continue;
      const std::string name = slot == 0 ? "all" : std::string(1, static_cast<char>(slot - 1));
      std::printf("%-4s %-8s %12lld %8lld %8lld %8lld %8lld %10lld\n", name.c_str(), kParserName[p],
                  static_cast<long long>(h->total_count), static_cast<long long>(hdr_value_at_percentile(h, 50)),
                  static_cast<long long>(hdr_value_at_percentile(h, 99)),
                  static_cast<long long>(hdr_value_at_percentile(h, 99.9)),
                  static_cast<long long>(hdr_value_at_percentile(h, 99.99)),
                  static_cast<long long>(hdr_max(h)));
      if (!o.out.empty()) {
        // Type bytes differ only in case for some types (h, H): name files by byte value.
        const std::string tag = slot == 0 ? "all" : std::to_string(slot - 1);
        const std::string path = o.out + "/" + kParserName[p] + "-" + tag + ".hgrm";
        if (FILE* f = std::fopen(path.c_str(), "w")) {
          hdr_percentiles_print(h, f, 5, 1.0, CLASSIC);
          std::fclose(f);
        }
      }
    }
  }
  std::printf("(ns per one-message replay)\n");
  for (auto& per : hist) {
    for (auto* h : per) hdr_close(h);
  }
  hdr_close(overhead);
  return 0;
}
