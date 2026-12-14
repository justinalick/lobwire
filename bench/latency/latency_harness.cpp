// Ping-pong latency harness for SPSC queues (issues #17, #18, #19).
//
// Topology: thread A sends a message to thread B over ring AB; B sends it back
// over ring BA. One sample is one round trip measured on thread A. Results are
// round-trip times. RTT/2 is not one-way latency and is never reported as such.
//
// Modes (see docs/METHODOLOGY.md, "Coordinated omission"):
//   closed  A sends the next message only after the previous reply arrives.
//           Every sample is recorded, slow ones included; nothing is dropped.
//           A stall delays every later request, so this mode under-reports
//           the tail a real sender with its own schedule would see.
//   open    A sends on a fixed schedule (--rate). Latency is measured from the
//           scheduled send time, not the actual one, so time A spent unable to
//           send (ring full, B stalled, A descheduled) counts against the
//           queue. Tail numbers are quoted from this mode.
//
// Clock: see clock.hpp. The harness refuses to run without an invariant
// counter unless --dev is given; --dev output is stamped NOT PUBLISHABLE.
// Output is also NOT PUBLISHABLE when either thread is not pinned, or when any
// sample fell outside the histogram range and was dropped.
//
// HOT PATH: the measured loops below do no allocation, no locking, and no I/O.
// hdr_record_value only updates counts in a preallocated array.

#include "../queues.hpp"
#include "clock.hpp"

#include <hdr/hdr_histogram.h>
#include <hdr/hdr_histogram_log.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#endif
#include <sys/utsname.h>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

#ifndef LOBWIRE_CXX_FLAGS
#define LOBWIRE_CXX_FLAGS "unknown"
#endif

namespace {

using namespace lobwire::latency;

// ---------------------------------------------------------------------------
// Options
// ---------------------------------------------------------------------------

struct Options {
  std::string queue = "lobwire64";
  std::size_t capacity = 1024;
  std::size_t payload = 64;
  std::string mode = "closed";
  double rate = 0;                    // messages per second, open mode
  std::uint64_t samples = 10'000'000;  // recorded samples, after warmup
  std::uint64_t warmup_samples = 1'000'000;
  double warmup_seconds = 1.0;
  int cpu_a = -1;
  int cpu_b = -1;
  bool dev = false;
  bool mlock = true;          // --no-mlock: for sanitizer builds (huge shadow mappings)
  bool qualified_vm = false;  // operator asserts a dedicated-vCPU VM (docs/HARDWARE.md)
  std::string hdr_log;      // HdrHistogram interval log (base64, compressed)
  std::string percentiles;  // .hgrm percentile distribution text
  int run_index = -1;       // recorded only
  bool open_t1_after_pop = false;  // --open-t1 after-pop (see run_open)
};

[[noreturn]] void usage() {
  std::fprintf(stderr,
               "usage: lobwire_latency [--queue lobwire64|lobwire128|rigtorp|boost]\n"
               "         [--capacity 64|1024] [--payload 16|64|256]\n"
               "         [--mode closed|open] [--rate MSGS_PER_SEC]\n"
               "         [--samples N] [--warmup-samples N] [--warmup-seconds S]\n"
               "         [--cpus A,B] [--hdr-log FILE] [--percentiles FILE]\n"
               "         [--run-index I] [--dev] [--qualified-vm] [--no-mlock]\n"
               "         [--open-t1 callback|after-pop]\n");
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
    if (a == "--queue") o.queue = val();
    else if (a == "--capacity") o.capacity = std::strtoull(val().c_str(), nullptr, 10);
    else if (a == "--payload") o.payload = std::strtoull(val().c_str(), nullptr, 10);
    else if (a == "--mode") o.mode = val();
    else if (a == "--rate") o.rate = std::strtod(val().c_str(), nullptr);
    else if (a == "--samples") o.samples = std::strtoull(val().c_str(), nullptr, 10);
    else if (a == "--warmup-samples") o.warmup_samples = std::strtoull(val().c_str(), nullptr, 10);
    else if (a == "--warmup-seconds") o.warmup_seconds = std::strtod(val().c_str(), nullptr);
    else if (a == "--cpus") {
      const std::string v = val();
      char* end = nullptr;
      o.cpu_a = static_cast<int>(std::strtol(v.c_str(), &end, 10));
      if (end == nullptr || *end != ',') usage();
      o.cpu_b = static_cast<int>(std::strtol(end + 1, nullptr, 10));
    } else if (a == "--hdr-log") o.hdr_log = val();
    else if (a == "--percentiles") o.percentiles = val();
    else if (a == "--run-index") o.run_index = std::atoi(val().c_str());
    else if (a == "--dev") o.dev = true;
    else if (a == "--qualified-vm") o.qualified_vm = true;
    else if (a == "--no-mlock") o.mlock = false;
    else if (a == "--open-t1") {
      const std::string v = val();
      if (v == "after-pop") o.open_t1_after_pop = true;
      else if (v != "callback") usage();
    }
    else usage();
  }
  if (o.mode != "closed" && o.mode != "open") usage();
  if (o.mode == "open" && !(o.rate > 0)) {
    std::fprintf(stderr, "--mode open requires --rate > 0\n");
    std::exit(2);
  }
  return o;
}

// ---------------------------------------------------------------------------
// Machine block
// ---------------------------------------------------------------------------

std::string cpu_model() {
#if defined(__APPLE__)
  char buf[256] = {};
  std::size_t len = sizeof(buf);
  if (sysctlbyname("machdep.cpu.brand_string", buf, &len, nullptr, 0) == 0) return buf;
  return "unknown";
#else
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
#endif
}

bool pin(int cpu, std::string& why) {
#if defined(__linux__)
  if (cpu < 0) {
    why = "no --cpus given";
    return false;
  }
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  const int rc = pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
  if (rc != 0) {
    why = std::string("pthread_setaffinity_np failed: ") + std::strerror(rc);
    return false;
  }
  return true;
#else
  (void)cpu;
  why = "no hard thread affinity on this OS (macOS: to verify)";
  return false;
#endif
}

// ---------------------------------------------------------------------------
// Payload and ping-pong
// ---------------------------------------------------------------------------

template <std::size_t Bytes>
struct Msg {
  static_assert(Bytes >= 16 && Bytes % 8 == 0);
  // w[0]: sequence number (~0 = stop). w[1]: scheduled send time in ticks
  // (open mode) or send time (closed mode).
  std::array<std::uint64_t, Bytes / 8> w;
};

constexpr std::uint64_t kStop = ~0ull;

struct Result {
  std::uint64_t recorded = 0;
  std::uint64_t warmup = 0;
  std::uint64_t errors = 0;
  std::uint64_t dropped = 0;   // hdr_record_value refused the value (out of range)
  double seconds = 0;          // measured phase wall time
  double achieved_rate = 0;    // sends per second during measured phase
};

// The pin result is written to pinned/why before the release increment of
// `ready`. Thread A reads them only after its acquire load of `ready` sees the
// increment, so the writes happen-before the reads and there is no data race
// (release/acquire on the same atomic; relaxed would not order the plain
// writes).
template <typename Queue, typename M>
void echo_thread(Queue& ab, Queue& ba, int cpu, std::atomic<int>& ready, bool& pinned,
                 std::string& why) {
  pinned = pin(cpu, why);
  ready.fetch_add(1, std::memory_order_release);
  bool stop = false;
  M tmp{};
  while (!stop) {
    // HOT PATH: consume one message, send it back unchanged.
    if (ab.try_consume([&](const M& m) { tmp = m; })) {
      stop = tmp.w[0] == kStop;
      while (!ba.try_push(tmp)) {
      }
    }
  }
}

template <typename Queue, typename M>
Result run_closed(Queue& ab, Queue& ba, const Options& o, const Calibration& cal,
                  hdr_histogram* h) {
  Result r;
  const double ns_per_tick = 1.0 / cal.ticks_per_ns;
  const std::uint64_t warmup_ticks =
      static_cast<std::uint64_t>(o.warmup_seconds * 1e9 * cal.ticks_per_ns);
  M m{};
  M reply{};
  std::uint64_t seq = 0;

  // Warmup: until both the sample count and the time have passed.
  const std::uint64_t w0 = ticks();
  while (r.warmup < o.warmup_samples || ticks() - w0 < warmup_ticks) {
    m.w[0] = seq++;
    while (!ab.try_push(m)) {
    }
    while (!ba.try_consume([&](const M& x) { reply = x; })) {
    }
    ++r.warmup;
  }

  const std::uint64_t start = ticks();
  // ---- measured region (HOT PATH) ----
  for (std::uint64_t i = 0; i < o.samples; ++i) {
    m.w[0] = seq;
    const std::uint64_t t0 = ticks();
    m.w[1] = t0;
    while (!ab.try_push(m)) {
    }
    while (!ba.try_consume([&](const M& x) { reply = x; })) {
    }
    const std::uint64_t t1 = ticks();
    if (reply.w[0] != seq) ++r.errors;
    ++seq;
    if (!hdr_record_value(h, std::llround(static_cast<double>(t1 - t0) * ns_per_tick)))
      ++r.dropped;
  }
  // ---- end measured region ----
  const std::uint64_t end = ticks();
  r.recorded = o.samples;
  r.seconds = static_cast<double>(end - start) * ns_per_tick * 1e-9;
  r.achieved_rate = static_cast<double>(o.samples) / r.seconds;
  return r;
}

// T1AfterPop is a template parameter so the default measured loop carries no
// extra branch.
template <typename Queue, typename M, bool T1AfterPop>
Result run_open(Queue& ab, Queue& ba, const Options& o, const Calibration& cal,
                hdr_histogram* h) {
  Result r;
  const double ns_per_tick = 1.0 / cal.ticks_per_ns;
  const double interval = 1e9 / o.rate * cal.ticks_per_ns;  // ticks, fractional
  // Warmup samples cover both the count and the time at the requested rate.
  const std::uint64_t warm = std::max<std::uint64_t>(
      o.warmup_samples, static_cast<std::uint64_t>(o.warmup_seconds * o.rate));
  const std::uint64_t total = warm + o.samples;

  M m{};
  std::uint64_t sent = 0;
  std::uint64_t received = 0;
  const std::uint64_t base = ticks();
  std::uint64_t measured_start = 0;

  // HOT PATH: the whole loop. The schedule is base + k * interval for message
  // k. A message is sent at or after its scheduled time; if A falls behind
  // (ring full, B stalled, A preempted), later messages go out back to back
  // and each one's latency still counts from its own scheduled time.
  while (received < total) {
    const std::uint64_t now = ticks();
    if (sent < total) {
      const std::uint64_t sched =
          base + static_cast<std::uint64_t>(static_cast<double>(sent) * interval);
      if (now >= sched) {
        m.w[0] = sent;
        m.w[1] = sched;
        if (ab.try_push(m)) {
          if (sent == warm) measured_start = now;
          ++sent;
        }
      }
    }
    if constexpr (!T1AfterPop) {
      // Default (all published open-loop runs): t1 is taken inside the
      // callback, before try_consume's release store of the read index.
      ba.try_consume([&](const M& x) {
        const std::uint64_t t1 = ticks();
        if (x.w[0] != received) ++r.errors;
        if (received >= warm) {
          if (!hdr_record_value(h, std::llround(static_cast<double>(t1 - x.w[1]) * ns_per_tick)))
            ++r.dropped;
        }
        ++received;
      });
    } else {
      // --open-t1 after-pop: t1 is taken after try_consume returns, the same
      // span closed mode times. Exists to test whether the open/closed gap
      // (v0.1 finding 5) is partly this difference.
      std::uint64_t seq_in = 0;
      std::uint64_t sched_in = 0;
      if (ba.try_consume([&](const M& x) {
            seq_in = x.w[0];
            sched_in = x.w[1];
          })) {
        const std::uint64_t t1 = ticks();
        if (seq_in != received) ++r.errors;
        if (received >= warm) {
          if (!hdr_record_value(h, std::llround(static_cast<double>(t1 - sched_in) * ns_per_tick)))
            ++r.dropped;
        }
        ++received;
      }
    }
  }
  const std::uint64_t end = ticks();
  r.warmup = warm;
  r.recorded = o.samples;
  r.seconds = static_cast<double>(end - measured_start) * ns_per_tick * 1e-9;
  // Achieved rate over the measured phase. Below the target means A could not
  // keep to the schedule; the samples are still valid (latency counts from the
  // schedule) but the run no longer measures the queue at the requested load.
  r.achieved_rate = static_cast<double>(o.samples) / r.seconds;
  return r;
}

template <typename Queue, typename M>
int run(const Options& o, const Calibration& cal, std::vector<std::string>& block,
        bool& publishable, std::vector<std::string>& reasons) {
  auto ab = std::make_unique<Queue>();
  auto ba = std::make_unique<Queue>();
  hdr_histogram* h = nullptr;
  // 1 ns to 10 s, 3 significant digits (ROADMAP, latency harness design).
  if (hdr_init(1, 10'000'000'000LL, 3, &h) != 0) {
    std::fprintf(stderr, "hdr_init failed\n");
    return 1;
  }

  std::atomic<int> ready{0};
  bool pinned_b = false;
  std::string why_b;
  std::thread b([&] { echo_thread<Queue, M>(*ab, *ba, o.cpu_b, ready, pinned_b, why_b); });
  std::string why_a;
  const bool pinned_a = pin(o.cpu_a, why_a);
  // Acquire pairs with the echo thread's release increment: after this loop,
  // pinned_b and why_b are safe to read (see echo_thread).
  while (ready.load(std::memory_order_acquire) == 0) {
  }
  if (!pinned_a) {
    publishable = false;
    reasons.push_back("thread A not pinned (" + why_a + ")");
  }
  if (!pinned_b) {
    publishable = false;
    reasons.push_back("thread B not pinned (" + why_b + ")");
  }
  block.push_back("pinning: A=" +
                  (pinned_a ? "cpu" + std::to_string(o.cpu_a) : std::string("none")) +
                  " B=" + (pinned_b ? "cpu" + std::to_string(o.cpu_b) : std::string("none")));

  const Result r = o.mode == "closed" ? run_closed<Queue, M>(*ab, *ba, o, cal, h)
                     : o.open_t1_after_pop ? run_open<Queue, M, true>(*ab, *ba, o, cal, h)
                                           : run_open<Queue, M, false>(*ab, *ba, o, cal, h);

  M stop{};
  stop.w[0] = kStop;
  while (!ab->try_push(stop)) {
  }
  b.join();

  block.push_back("warmup_samples: " + std::to_string(r.warmup));
  block.push_back("recorded_samples: " + std::to_string(r.recorded - r.dropped));
  block.push_back("dropped_samples: " + std::to_string(r.dropped));
  block.push_back("measured_seconds: " + std::to_string(r.seconds));
  if (o.mode == "open") {
    block.push_back("target_rate: " + std::to_string(o.rate));
    block.push_back("achieved_rate: " + std::to_string(r.achieved_rate));
    if (r.achieved_rate < 0.99 * o.rate) {
      reasons.push_back("open loop could not sustain the target rate");
      publishable = false;
    }
  }
  if (r.dropped != 0) {
    publishable = false;
    reasons.push_back("samples outside the histogram range were dropped");
  }
  if (r.errors != 0) {
    block.push_back("SEQUENCE ERRORS: " + std::to_string(r.errors));
    publishable = false;
    reasons.push_back("sequence errors");
  }
  block.push_back(std::string("publishable: ") + (publishable ? "yes" : "NO"));
  for (const auto& why : reasons) block.push_back("not_publishable_because: " + why);

  // ---- report ----
  for (const auto& line : block) std::printf("# %s\n", line.c_str());
  const double ps[] = {50.0, 90.0, 99.0, 99.9, 99.99};
  std::printf("%-8s %12s\n", "pct", "rtt_ns");
  for (double p : ps) {
    std::printf("p%-7g %12lld\n", p, static_cast<long long>(hdr_value_at_percentile(h, p)));
  }
  std::printf("%-8s %12lld\n", "max", static_cast<long long>(hdr_max(h)));
  std::printf("%-8s %12lld\n", "min", static_cast<long long>(hdr_min(h)));
  if (!publishable) std::printf("*** NOT PUBLISHABLE ***\n");

  if (!o.percentiles.empty()) {
    if (FILE* f = std::fopen(o.percentiles.c_str(), "w")) {
      for (const auto& line : block) std::fprintf(f, "# %s\n", line.c_str());
      hdr_percentiles_print(h, f, 5, 1.0, CLASSIC);
      std::fclose(f);
    } else {
      std::fprintf(stderr, "cannot write %s\n", o.percentiles.c_str());
      return 1;
    }
  }
  if (!o.hdr_log.empty()) {
    FILE* f = std::fopen(o.hdr_log.c_str(), "w");
    if (f == nullptr) {
      std::fprintf(stderr, "cannot write %s\n", o.hdr_log.c_str());
      return 1;
    }
    std::string prefix;
    for (const auto& line : block) prefix += line + "\n#";
    hdr_log_writer writer;
    hdr_log_writer_init(&writer);
    hdr_timespec t0{};
    hdr_timespec t1{};
    t1.tv_sec = static_cast<decltype(t1.tv_sec)>(r.seconds);
    hdr_log_write_header(&writer, f, prefix.c_str(), &t0);
    hdr_log_write(&writer, f, &t0, &t1, h);
    std::fclose(f);
  }
  hdr_close(h);
  return 0;
}

template <std::size_t Bytes, std::size_t Cap>
int dispatch_queue(const Options& o, const Calibration& cal, std::vector<std::string>& block,
                   bool& publishable, std::vector<std::string>& reasons) {
  using M = Msg<Bytes>;
  using namespace lobwire::bench;
  if (o.queue == "lobwire64")
    return run<LobwireQueue<M, Cap, 64>, M>(o, cal, block, publishable, reasons);
  if (o.queue == "lobwire128")
    return run<LobwireQueue<M, Cap, 128>, M>(o, cal, block, publishable, reasons);
  if (o.queue == "rigtorp") return run<RigtorpQueue<M, Cap>, M>(o, cal, block, publishable, reasons);
  if (o.queue == "boost") return run<BoostQueue<M, Cap>, M>(o, cal, block, publishable, reasons);
  usage();
}

template <std::size_t Bytes>
int dispatch_capacity(const Options& o, const Calibration& cal, std::vector<std::string>& block,
                      bool& publishable, std::vector<std::string>& reasons) {
  if (o.capacity == 64) return dispatch_queue<Bytes, 64>(o, cal, block, publishable, reasons);
  if (o.capacity == 1024) return dispatch_queue<Bytes, 1024>(o, cal, block, publishable, reasons);
  usage();
}

}  // namespace

int main(int argc, char** argv) {
  const Options o = parse(argc, argv);

  bool publishable = true;
  std::vector<std::string> reasons;
  const bool invariant = invariant_counter();
  if (!invariant) {
    if (!o.dev) {
      std::fprintf(stderr,
                   "refusing to run: no invariant TSC reported (CPUID 0x80000007 EDX bit 8).\n"
                   "Latency measured with a variable-rate counter is meaningless. Use a\n"
                   "qualified machine (docs/HARDWARE.md), or pass --dev for a development\n"
                   "run whose output is stamped NOT PUBLISHABLE.\n");
      return 3;
    }
    publishable = false;
    reasons.push_back("no invariant TSC (--dev override)");
  } else if (o.dev) {
    publishable = false;
    reasons.push_back("--dev given");
  }

  // An invariant TSC is necessary, not sufficient: shared-vCPU guests can
  // report one. Under a hypervisor the output is publishable only if the
  // operator asserts, with --qualified-vm, that the VM meets the checklist in
  // docs/HARDWARE.md (dedicated vCPUs, isolation, hiccup test).
  const bool hypervisor = running_under_hypervisor();
  if (hypervisor && !o.qualified_vm) {
    publishable = false;
    reasons.push_back("hypervisor flag set and --qualified-vm not given");
  }

#if defined(__linux__)
  // Lock current and future pages so the measured loops never page-fault.
  const bool locked = o.mlock && mlockall(MCL_CURRENT | MCL_FUTURE) == 0;
#else
  const bool locked = false;
#endif
  if (!locked) reasons.push_back("memory not locked (mlockall unavailable, failed, or --no-mlock)");
  if (!locked) publishable = false;

  const Calibration cal = calibrate();
  utsname u{};
  uname(&u);

  std::vector<std::string> block;
  block.push_back("lobwire latency harness");
  if (o.run_index >= 0) block.push_back("run_index: " + std::to_string(o.run_index));
  block.push_back("cpu: " + cpu_model());
  block.push_back(std::string("os: ") + u.sysname + " " + u.release + " " + u.machine);
#if defined(__clang__)
  block.push_back(std::string("compiler: clang ") + __clang_version__);
#elif defined(__GNUC__)
  block.push_back(std::string("compiler: gcc ") + __VERSION__);
#endif
  block.push_back(std::string("flags: ") + LOBWIRE_CXX_FLAGS);
  block.push_back(std::string("boost: ") + BOOST_LIB_VERSION + ", rigtorp: v2.0.1, hdrhistogram_c: 0.12.1");
  block.push_back(std::string("counter: ") + counter_name());
  block.push_back(std::string("invariant_counter: ") + (invariant ? "yes" : "no"));
  block.push_back(std::string("hypervisor_flag: ") + (hypervisor ? "set" : "clear") +
                  (o.qualified_vm ? " (--qualified-vm asserted)" : ""));
  block.push_back("ticks_per_ns: " + std::to_string(cal.ticks_per_ns) +
                  " (calibrated vs CLOCK_MONOTONIC_RAW, 250 ms)");
  if (cal.architectural_hz != 0)
    block.push_back("counter_hz_architectural: " + std::to_string(cal.architectural_hz));
  block.push_back("resolution_ns: " + std::to_string(cal.resolution_ns));
  block.push_back(std::string("mlockall: ") + (locked ? "yes" : "no"));
  block.push_back("queue: " + o.queue + ", capacity: " + std::to_string(o.capacity) +
                  ", payload_bytes: " + std::to_string(o.payload));
  block.push_back("mode: " + o.mode + " (round trip, ns)");
  if (o.mode == "open")
    block.push_back(std::string("open_t1: ") + (o.open_t1_after_pop ? "after-pop" : "callback"));

  switch (o.payload) {
    case 16: return dispatch_capacity<16>(o, cal, block, publishable, reasons);
    case 64: return dispatch_capacity<64>(o, cal, block, publishable, reasons);
    case 256: return dispatch_capacity<256>(o, cal, block, publishable, reasons);
    default: usage();
  }
}
