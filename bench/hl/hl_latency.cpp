// Per-message parse latency: lobwire's Hyperliquid parser versus the simdjson
// On Demand reference, one frame at a time, recorded in HdrHistogram.
//
// What one sample is: the time of one parse call on one frame, read with the
// cycle counter from bench/latency/clock.hpp (fenced RDTSC on x86, CNTVCT_EL0
// on ARM) immediately before and after the call. The counter read overhead
// is measured and printed, not subtracted.
//
// Method:
//   - Every frame of the corpus is first parsed by both parsers and the
//     outputs compared; the run aborts on any difference.
//   - One warmup pass over the corpus is discarded.
//   - Each measured pass visits frames in corpus (arrival) order. For each
//     frame both parsers are timed back to back; which goes first alternates
//     by pass, so neither always runs on a cache warmed by the other.
//   - Every sample is recorded. Nothing is dropped, so interrupts and other
//     stalls show up in p99.9 and max.
//
// Coordinated omission: this measures service time of a synchronous call in
// a closed loop with no arrival schedule and no queue, so no waiting time is
// hidden by the loop. Queueing under a real arrival process is a pipeline
// property and is measured in v0.5, where recv_ns.txt from scripts/hl-record.py
// can drive an open-loop replay.
//
// Corpus: LOBWIRE_HL_CORPUS=<dir>, else the synthetic fixtures.
//
// Usage: lobwire_hl_latency [--passes N] [--cpu K] [--out DIR] [--dev]
//   --cpu K   pin the thread to CPU K (Linux)
//   --out DIR write one .hgrm percentile file per (parser, channel)
//   --dev     allow a run that cannot be published (no pinning, hypervisor,
//             non-invariant counter); the output then says NOT PUBLISHABLE

#include "corpus.hpp"
#include "hl_simdjson.hpp"
#include "../latency/clock.hpp"

#include <lobwire/hl/messages.hpp>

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
#include <string>
#include <vector>

#ifndef LOBWIRE_CXX_FLAGS
#define LOBWIRE_CXX_FLAGS "unknown"
#endif

namespace {

using namespace lobwire::hl;
namespace lat = lobwire::latency;

struct Options {
  int passes = 50;
  int cpu = -1;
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

constexpr const char* kChannelName[4] = {"all", "l2Book", "trades", "bbo"};
constexpr const char* kParserName[2] = {"lobwire", "simdjson"};

struct Histograms {
  // [parser][channel], channel 0 is all frames.
  std::array<std::array<hdr_histogram*, 4>, 2> h{};
  Histograms() {
    for (auto& per_parser : h) {
      for (auto*& x : per_parser) {
        // 1 ns to 10 s, 3 significant digits (same as the v0.1 harness).
        if (hdr_init(1, 10'000'000'000LL, 3, &x) != 0) std::abort();
      }
    }
  }
  ~Histograms() {
    for (auto& per_parser : h) {
      for (auto* x : per_parser) hdr_close(x);
    }
  }
  void record(int parser, std::size_t channel, std::int64_t ns) {
    hdr_record_value(h[static_cast<std::size_t>(parser)][0], ns);
    hdr_record_value(h[static_cast<std::size_t>(parser)][channel], ns);
  }
};

}  // namespace

int main(int argc, char** argv) {
  const Options o = parse_args(argc, argv);
  const bench::Corpus corpus = bench::load_corpus(bench::corpus_dir());

  // Validate and record each frame's channel. Not timed.
  std::vector<Trade> ta(4096), tb(4096);
  Message a, b;
  a.trade_buf = ta;
  b.trade_buf = tb;
  reference::SimdjsonParser ref;
  std::vector<std::size_t> frames;
  std::vector<std::size_t> channel;
  for (std::size_t i = 0; i < corpus.size(); ++i) {
    const ParseResult r = parse_message(corpus.frame(i), corpus.coins, a);
    if (r.error == ParseError::kUnsupportedChannel) continue;
    const ParseError e = ref.parse(corpus.padded(i), corpus.coins, b);
    if (!r.ok() || e != ParseError::kOk || !bench::same_message(a, b)) {
      std::fprintf(stderr, "corpus frame %zu: lobwire %s, simdjson %s: aborting\n", i, to_string(r.error),
                   to_string(e));
      return 2;
    }
    frames.push_back(i);
    channel.push_back(static_cast<std::size_t>(a.channel));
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
  auto to_ns = [&](std::uint64_t ticks) {
    const auto ns = static_cast<std::int64_t>(std::llround(static_cast<double>(ticks) / cal.ticks_per_ns));
    return ns < 1 ? std::int64_t{1} : ns;
  };

  // Counter overhead: back-to-back reads.
  hdr_histogram* overhead = nullptr;
  hdr_init(1, 10'000'000'000LL, 3, &overhead);
  for (int i = 0; i < 100000; ++i) {
    const std::uint64_t t0 = lat::ticks();
    const std::uint64_t t1 = lat::ticks();
    hdr_record_value(overhead, to_ns(t1 - t0));
  }

  Histograms hist;
  auto time_one = [&](int parser, std::size_t i) -> std::uint64_t {
    std::uint64_t t0 = 0;
    std::uint64_t t1 = 0;
    if (parser == 0) {
      t0 = lat::ticks();
      ParseResult r = parse_message(corpus.frame(i), corpus.coins, a);
      t1 = lat::ticks();
      if (!r.ok()) std::abort();
    } else {
      t0 = lat::ticks();
      ParseError e = ref.parse(corpus.padded(i), corpus.coins, b);
      t1 = lat::ticks();
      if (e != ParseError::kOk) std::abort();
    }
    return t1 - t0;
  };

  for (int pass = -1; pass < o.passes; ++pass) {  // pass -1 is warmup
    const int first = pass < 0 ? 0 : pass % 2;
    for (std::size_t k = 0; k < frames.size(); ++k) {
      const std::size_t i = frames[k];
      const std::uint64_t d0 = time_one(first, i);
      const std::uint64_t d1 = time_one(1 - first, i);
      if (pass < 0) continue;
      hist.record(first, channel[k], to_ns(d0));
      hist.record(1 - first, channel[k], to_ns(d1));
    }
  }

  utsname u{};
  uname(&u);
  std::printf("lobwire hl_latency\n");
  std::printf("cpu: %s\n", cpu_model().c_str());
  std::printf("os: %s %s %s\n", u.sysname, u.release, u.machine);
#if defined(__clang__)
  std::printf("compiler: clang %s\n", __clang_version__);
#elif defined(__GNUC__)
  std::printf("compiler: gcc %s\n", __VERSION__);
#endif
  std::printf("flags: %s\n", LOBWIRE_CXX_FLAGS);
  std::printf("simdjson: %s, kernel %s\n", SIMDJSON_VERSION, simdjson::builtin_implementation()->name().c_str());
  std::printf("counter: %s, ticks_per_ns %.4f, invariant %s\n", lat::counter_name(), cal.ticks_per_ns,
              lat::invariant_counter() ? "yes" : "no");
  std::printf("pinned: %s\n", pinned ? std::to_string(o.cpu).c_str() : "no");
  std::printf("corpus: %s (%zu frames timed)\n", corpus.dir.c_str(), frames.size());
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
  std::printf("\n%-8s %-9s %10s %8s %8s %8s %8s %10s\n", "channel", "parser", "samples", "p50", "p99", "p99.9",
              "p99.99", "max");
  for (std::size_t ch = 0; ch < 4; ++ch) {
    for (int p = 0; p < 2; ++p) {
      hdr_histogram* h = hist.h[static_cast<std::size_t>(p)][ch];
      if (h->total_count == 0) continue;
      std::printf("%-8s %-9s %10lld %8lld %8lld %8lld %8lld %10lld\n", kChannelName[ch], kParserName[p],
                  static_cast<long long>(h->total_count), static_cast<long long>(hdr_value_at_percentile(h, 50)),
                  static_cast<long long>(hdr_value_at_percentile(h, 99)),
                  static_cast<long long>(hdr_value_at_percentile(h, 99.9)),
                  static_cast<long long>(hdr_value_at_percentile(h, 99.99)),
                  static_cast<long long>(hdr_max(h)));
      if (!o.out.empty()) {
        const std::string path = o.out + "/" + kParserName[p] + "-" + kChannelName[ch] + ".hgrm";
        if (FILE* f = std::fopen(path.c_str(), "w")) {
          hdr_percentiles_print(h, f, 5, 1.0, CLASSIC);
          std::fclose(f);
        }
      }
    }
  }
  std::printf("(ns per parse call)\n");
  hdr_close(overhead);
  return 0;
}
