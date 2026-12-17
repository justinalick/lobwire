// v0.5 wire-to-book pipeline harness: receives lobwire datagrams from
// lobwire_itch_udp_send, decodes ITCH, and applies order messages to a Book,
// stamping every order message along the way (docs/PIPELINE.md).
//
// Stamps, all from one counter (bench/latency/clock.hpp), shared with the
// sender because both run on one box:
//   T0  intended send time, from the datagram header (the sender's timetable)
//   T1  after recvmmsg returns the batch holding the datagram
//   T2  after the message is decoded into a book event (split: also the
//       moment the push starts)
//   T4  after the book thread takes it from the ring  (split only)
//   T5  after Book::apply returns
// There is no T3 "after the push" inside the event: once pushed, the slot
// belongs to the consumer, so a stamp written after the push cannot travel
// with it. The ring stage T4 - T2 therefore covers the push call, the wait in
// the ring and the cross-core transfer; the push call alone is timed on the
// receive thread in its own histogram, which is not part of the sum.
//
// Topologies:
//   fused  one thread: receive, decode, book.
//   split  receive and decode on one thread, book on another, joined by the
//          v0.1.1 SpscRing (default padding for the architecture).
//
// Stage histograms are differences of consecutive stamps, so they add up to
// T5 - T0 for every message. Each stage includes waiting: T2 - T1 for the
// k-th message of a batch includes the work on messages 0..k-1 of that batch
// (and, fused, their book updates); T4 - T3 includes time the event sat in the
// ring. That is the latency each message saw, which is the point.
//
// Coordinated omission: T0 is when the timetable said the datagram should be
// sent, so a stall anywhere (sender, kernel, receiver, ring, book) shows up in
// T5 - T0 for every message queued behind it. Lost datagrams end the run: a
// histogram that silently skips dropped messages would understate the tail.
//
// Only order messages (A F E C X D U) are timed end to end; other types are
// decoded and counted, and their decode time lands in the next order
// message's T2 - T1.
//
// Hot path (the receive loop and the book loop): no allocation, exceptions or
// locks. hdr_record_value does not allocate.
//
// Usage: lobwire_itch_pipeline --mode fused|split [--port 0] [--host 127.0.0.1]
//          [--rx-cpu K] [--book-cpu K] [--rcvbuf B] [--batch 64]
//          [--warmup N] [--timeout-s 60] [--label TEXT] [--csv FILE] [--dev]
//          [--hide-counts]
//   --hide-counts leaves out every message and datagram count (for runs on a
//   licensed sample file, whose results may publish timings only).
//   --timeout-s is an idle timeout: the run fails after that long with no
//   datagram, however long the whole run lasts.
//   Prints "listening on port N" first. Refuses to run unpinned, without an
//   invariant counter, or under a hypervisor unless --dev (such runs are not
//   publishable; CLAUDE.md).

#include "../latency/clock.hpp"

#include <lobwire/feed/udp.hpp>
#include <lobwire/itch/book.hpp>
#include <lobwire/itch/itch.hpp>
#include <lobwire/spsc_ring.hpp>

#include <hdr/hdr_histogram.h>
#include <pthread.h>
#include <sched.h>
#include <sys/utsname.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#ifndef LOBWIRE_CXX_FLAGS
#define LOBWIRE_CXX_FLAGS "unknown"
#endif

namespace {

namespace feed = lobwire::feed;
namespace li = lobwire::itch;
namespace lat = lobwire::latency;

// One order message on its way to the book, with its stamps. Trivially
// copyable so the ring moves it with a plain copy.
struct Event {
  std::uint64_t t0 = 0;
  std::uint64_t t1 = 0;
  std::uint64_t t2 = 0;
  std::uint64_t ref = 0;
  std::uint64_t new_ref = 0;  // U only
  std::uint32_t shares = 0;
  li::Price4 price = 0;
  std::uint16_t locate = 0;
  char type = 0;  // ITCH type byte; 0 = end of stream
  char side = 0;
};
static_assert(std::is_trivially_copyable_v<Event>);
static_assert(sizeof(Event) == 56, "docs/PIPELINE.md gives the event size");

// Decoded message -> Event. Returns false for types the book ignores.
struct ToEvent {
  Event& e;
  bool operator()(const li::AddOrder& m) const noexcept { return set('A', m.c.stock_locate, m.order_ref, m.side, m.shares, m.price); }
  bool operator()(const li::AddOrderMpid& m) const noexcept { return set('F', m.c.stock_locate, m.order_ref, m.side, m.shares, m.price); }
  bool operator()(const li::OrderExecuted& m) const noexcept { return set('E', m.c.stock_locate, m.order_ref, 0, m.executed_shares, 0); }
  bool operator()(const li::OrderExecutedWithPrice& m) const noexcept {
    return set('C', m.c.stock_locate, m.order_ref, 0, m.executed_shares, m.execution_price);
  }
  bool operator()(const li::OrderCancel& m) const noexcept { return set('X', m.c.stock_locate, m.order_ref, 0, m.cancelled_shares, 0); }
  bool operator()(const li::OrderDelete& m) const noexcept { return set('D', m.c.stock_locate, m.order_ref, 0, 0, 0); }
  bool operator()(const li::OrderReplace& m) const noexcept {
    e.new_ref = m.new_order_ref;
    return set('U', m.c.stock_locate, m.original_order_ref, 0, m.shares, m.price);
  }
  template <class T>
  bool operator()(const T&) const noexcept {
    return false;
  }
  bool set(char type, std::uint16_t locate, std::uint64_t ref, char side, std::uint32_t shares, li::Price4 price) const noexcept {
    e.type = type;
    e.locate = locate;
    e.ref = ref;
    e.side = side;
    e.shares = shares;
    e.price = price;
    return true;
  }
};

li::BookError apply(li::Book& b, const Event& e) noexcept {
  const li::Common c{e.locate, 0, 0};
  switch (e.type) {
    case 'A':
      return b.apply(li::AddOrder{c, e.ref, e.side, e.shares, li::Symbol{}, e.price});
    case 'F':
      return b.apply(li::AddOrderMpid{c, e.ref, e.side, e.shares, li::Symbol{}, e.price, li::Mpid{}});
    case 'E':
      return b.apply(li::OrderExecuted{c, e.ref, e.shares, 0});
    case 'C':
      return b.apply(li::OrderExecutedWithPrice{c, e.ref, e.shares, 0, 'Y', e.price});
    case 'X':
      return b.apply(li::OrderCancel{c, e.ref, e.shares});
    case 'D':
      return b.apply(li::OrderDelete{c, e.ref});
    case 'U':
      return b.apply(li::OrderReplace{c, e.ref, e.new_ref, e.shares, e.price});
    default:
      return li::BookError::kOk;
  }
}

enum Stage : std::size_t { kWire, kParse, kRing, kBook, kEndToEnd, kInProcess, kPushCall, kStages };
constexpr std::array<const char*, kStages> kStageName{"wire T1-T0",       "parse T2-T1",      "ring T4-T2",
                                                     "book T5-T4|T5-T2", "end-to-end T5-T0", "in-process T5-T1",
                                                     "push call (rx thread)"};

class Recorder {
 public:
  Recorder(double ticks_per_ns, std::uint64_t warmup) : ticks_per_ns_(ticks_per_ns), warmup_(warmup) {
    for (auto*& h : hist_) {
      if (hdr_init(1, 60'000'000'000LL, 3, &h) != 0) std::abort();
    }
  }
  ~Recorder() {
    for (auto* h : hist_) hdr_close(h);
  }
  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;

  // Hot path. Called by the thread that applied the event to the book.
  // t4 is unused in fused mode.
  void record(const Event& e, std::uint64_t t4, std::uint64_t t5, bool split) noexcept {
    if (seen_++ < warmup_) return;
    put(kWire, e.t0, e.t1);
    put(kParse, e.t1, e.t2);
    if (split) {
      put(kRing, e.t2, t4);
      put(kBook, t4, t5);
    } else {
      put(kBook, e.t2, t5);
    }
    put(kEndToEnd, e.t0, t5);
    put(kInProcess, e.t1, t5);
  }

  // Hot path. Called only by the receive thread (split mode), which is the
  // only writer of that histogram.
  void record_push(std::uint64_t before, std::uint64_t after, std::uint64_t index) noexcept {
    if (index < warmup_) return;
    // Both stamps come from this thread's core, so after >= before; no
    // shared counter is touched.
    const std::uint64_t d = after > before ? after - before : 0;
    hdr_record_value(hist_[kPushCall], std::max<std::int64_t>(1, std::llround(static_cast<double>(d) / ticks_per_ns_)));
  }

  const hdr_histogram* hist(std::size_t s) const noexcept { return hist_[s]; }
  std::uint64_t negative() const noexcept { return negative_; }

 private:
  void put(Stage s, std::uint64_t from, std::uint64_t to) noexcept {
    // Counters of different cores can disagree by a few ticks; a stamp that
    // reads earlier than the one before it is counted and recorded as 1 ns,
    // never wrapped into a huge value.
    std::int64_t ns = 1;
    if (to > from) {
      ns = std::max<std::int64_t>(1, std::llround(static_cast<double>(to - from) / ticks_per_ns_));
    } else if (to < from) {
      ++negative_;
    }
    hdr_record_value(hist_[s], ns);
  }
  std::uint64_t negative_ = 0;  // written only by the thread that calls record()
  std::array<hdr_histogram*, kStages> hist_{};
  double ticks_per_ns_;
  std::uint64_t warmup_;
  std::uint64_t seen_ = 0;
};

struct Options {
  std::string mode;
  std::string host = "127.0.0.1";
  int port = 0;
  int rx_cpu = -1;
  int book_cpu = -1;
  int rcvbuf = 0;
  std::size_t batch = 64;
  std::uint64_t warmup = 0;
  int timeout_s = 60;
  std::string label;
  std::string csv;
  bool dev = false;
  bool hide_counts = false;
};

[[noreturn]] void usage(const char* why) {
  std::fprintf(stderr, "lobwire_itch_pipeline: %s\n", why);
  std::exit(1);
}

Options parse_args(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) usage((a + " needs a value").c_str());
      return argv[++i];
    };
    if (a == "--mode") {
      o.mode = next();
    } else if (a == "--host") {
      o.host = next();
    } else if (a == "--port") {
      o.port = std::atoi(next().c_str());
    } else if (a == "--rx-cpu") {
      o.rx_cpu = std::atoi(next().c_str());
    } else if (a == "--book-cpu") {
      o.book_cpu = std::atoi(next().c_str());
    } else if (a == "--rcvbuf") {
      o.rcvbuf = std::atoi(next().c_str());
    } else if (a == "--batch") {
      o.batch = std::strtoull(next().c_str(), nullptr, 10);
    } else if (a == "--warmup") {
      o.warmup = std::strtoull(next().c_str(), nullptr, 10);
    } else if (a == "--timeout-s") {
      o.timeout_s = std::atoi(next().c_str());
    } else if (a == "--label") {
      o.label = next();
    } else if (a == "--csv") {
      o.csv = next();
    } else if (a == "--hide-counts") {
      o.hide_counts = true;
    } else if (a == "--dev") {
      o.dev = true;
    } else {
      usage(("unknown argument " + a).c_str());
    }
  }
  if (o.mode != "fused" && o.mode != "split") usage("--mode fused|split is required");
  if (o.port < 0 || o.port > 65535) usage("--port 0..65535");
  return o;
}

bool pin(int cpu) {
  if (cpu < 0) return false;
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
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

// Outcome of the receive side, shared with main after the threads join.
struct RxResult {
  const char* failure = nullptr;  // static string; nullptr = clean end of stream
  std::uint64_t datagrams = 0;
  std::uint64_t messages = 0;      // decoded, all types
  std::uint64_t order_messages = 0;
  std::uint64_t ring_full_spins = 0;  // failed pushes while the ring was full
  std::uint64_t failed_seq = 0;
};

constexpr std::size_t kRingCapacity = 1u << 16;
using Ring = lobwire::SpscRing<Event, kRingCapacity>;

// Receive loop. Sink is called with each order Event after T2 is stamped.
// Returns when the end-of-stream datagram arrives or the run fails.
template <class Sink>
RxResult receive(feed::UdpReceiver& rx, int timeout_s, Sink&& sink) noexcept {
  RxResult r;
  feed::SequenceTracker seq;
  // Idle timeout: the run fails after timeout_s with no datagram, not after
  // timeout_s in total (a file-clock replay can run for minutes). The clock
  // is read only on the idle path; a batch just sets `active`.
  const auto timeout = std::chrono::seconds(timeout_s);
  auto deadline = std::chrono::steady_clock::now() + timeout;
  bool active = false;
  std::uint64_t idle = 0;
  for (;;) {
    const int n = rx.poll();
    const std::uint64_t t1 = lat::ticks();
    if (n < 0) {
      r.failure = "receive error";
      r.failed_seq = seq.next();
      return r;
    }
    if (n == 0) {
      if (++idle % 4096 == 0) {
        const auto now = std::chrono::steady_clock::now();
        if (active) {
          deadline = now + timeout;
          active = false;
        } else if (now > deadline) {
          r.failure = "timed out waiting for datagrams";
          r.failed_seq = seq.next();
          return r;
        }
      }
      continue;
    }
    active = true;
    for (int i = 0; i < n; ++i) {
      feed::Header h;
      bool decode_failed = false;
      const feed::DatagramError de =
          feed::parse(rx.datagram(static_cast<std::size_t>(i)), h, [&](std::span<const std::byte> m) {
            Event e;
            bool is_order = false;
            const li::Error err = li::decode(m, [&](const auto& msg) { is_order = ToEvent{e}(msg); });
            if (err == li::Error::kUnknownType) return;
            if (err != li::Error::kOk) {
              decode_failed = true;
              return;
            }
            ++r.messages;
            if (!is_order) return;
            e.t0 = h.t0;  // parse() fills h before the first message
            e.t1 = t1;
            e.t2 = lat::ticks();
            ++r.order_messages;
            sink(e);
          });
      if (de != feed::DatagramError::kOk) {
        r.failure = "malformed datagram";
        r.failed_seq = seq.next();
        return r;
      }
      if (seq.accept(h.seq) != feed::SequenceTracker::Result::kInOrder) {
        r.failure = "sequence break (datagrams lost or reordered)";
        r.failed_seq = h.seq;
        return r;
      }
      if (decode_failed) {
        r.failure = "ITCH decode error";
        r.failed_seq = h.seq;
        return r;
      }
      ++r.datagrams;
      if ((h.flags & feed::kFlagEnd) != 0) return r;
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  const Options o = parse_args(argc, argv);
  const bool split = o.mode == "split";

  feed::UdpReceiver::Options ro;
  ro.ipv4 = o.host;
  ro.port = static_cast<std::uint16_t>(o.port);
  ro.batch = o.batch;
  ro.rcvbuf = o.rcvbuf;
  ro.max_datagram = feed::kMaxDatagram;
  std::string err;
  auto rx = feed::UdpReceiver::open(ro, err);
  if (!rx) usage(err.c_str());

  std::vector<std::string> not_publishable;
  if (o.rx_cpu < 0 || (split && o.book_cpu < 0)) not_publishable.push_back("threads not pinned (--rx-cpu, --book-cpu)");
  if (!lat::invariant_counter()) not_publishable.push_back("cycle counter not invariant");
  if (lat::running_under_hypervisor()) not_publishable.push_back("hypervisor flag set");
  if (!not_publishable.empty() && !o.dev) {
    std::fprintf(stderr, "refusing to run: %s. Pass --dev for a run that will not be published.\n",
                 not_publishable.front().c_str());
    return 1;
  }

  const lat::Calibration cal = lat::calibrate();
  auto book = std::make_unique<li::Book>(li::BookCapacity{1u << 22, 1u << 21, 0});
  Recorder rec(cal.ticks_per_ns, o.warmup);

  hdr_histogram* overhead = nullptr;
  hdr_init(1, 10'000'000'000LL, 3, &overhead);
  for (int i = 0; i < 100000; ++i) {
    const std::uint64_t a = lat::ticks();
    const std::uint64_t b = lat::ticks();
    hdr_record_value(overhead, std::max<std::int64_t>(1, std::llround(static_cast<double>(b - a) / cal.ticks_per_ns)));
  }

  std::printf("listening on port %u (rcvbuf granted %d bytes)\n", rx->port(), rx->rcvbuf());
  std::fflush(stdout);

  RxResult r;
  li::BookError book_error = li::BookError::kOk;
  bool rx_pinned = false;
  bool book_pinned = false;
  if (!split) {
    rx_pinned = pin(o.rx_cpu);
    r = receive(*rx, o.timeout_s, [&](Event& e) {
      const li::BookError be = apply(*book, e);
      const std::uint64_t t5 = lat::ticks();
      if (be != li::BookError::kOk && book_error == li::BookError::kOk) book_error = be;
      rec.record(e, 0, t5, false);
    });
  } else {
    auto ring = std::make_unique<Ring>();
    std::atomic<bool> book_ready{false};
    std::thread book_thread([&] {
      book_pinned = pin(o.book_cpu);
      book_ready.store(true, std::memory_order_release);
      for (;;) {
        Event* p = ring->front();
        if (p == nullptr) continue;
        const std::uint64_t t4 = lat::ticks();
        const Event e = *p;
        ring->pop();
        if (e.type == 0) return;  // end of stream
        const li::BookError be = apply(*book, e);
        const std::uint64_t t5 = lat::ticks();
        if (be != li::BookError::kOk && book_error == li::BookError::kOk) book_error = be;
        rec.record(e, t4, t5, true);
      }
    });
    while (!book_ready.load(std::memory_order_acquire)) {
    }
    rx_pinned = pin(o.rx_cpu);
    std::uint64_t spins = 0;
    std::uint64_t pushed = 0;
    r = receive(*rx, o.timeout_s, [&](Event& e) {
      // A full ring means the book thread is behind. Spinning here is
      // backpressure: the socket buffer fills next, and a drop ends the run.
      while (!ring->try_push(e)) ++spins;
      rec.record_push(e.t2, lat::ticks(), pushed++);
    });
    Event end;
    end.type = 0;
    while (!ring->try_push(end)) ++spins;
    book_thread.join();
    r.ring_full_spins = spins;
  }

  // ---- Report. Not hot path. ----------------------------------------------
  utsname u{};
  uname(&u);
  std::printf("lobwire itch_pipeline%s%s\n", o.label.empty() ? "" : ": ", o.label.c_str());
  std::printf("mode: %s\n", o.mode.c_str());
  std::printf("cpu: %s\n", cpu_model().c_str());
  std::printf("os: %s %s %s\n", u.sysname, u.release, u.machine);
#if defined(__clang__)
  std::printf("compiler: clang %s\n", __clang_version__);
#elif defined(__GNUC__)
  std::printf("compiler: gcc %s\n", __VERSION__);
#endif
  std::printf("flags: %s\n", LOBWIRE_CXX_FLAGS);
  std::printf("counter: %s, ticks_per_ns %.4f, invariant %s\n", lat::counter_name(), cal.ticks_per_ns,
              lat::invariant_counter() ? "yes" : "no");
  std::printf("pinned: rx %s, book %s\n", rx_pinned ? std::to_string(o.rx_cpu).c_str() : "no",
              split ? (book_pinned ? std::to_string(o.book_cpu).c_str() : "no") : "(same thread)");
  std::printf("transport: UDP loopback %s, recvmmsg batch %zu, rcvbuf granted %d\n", o.host.c_str(), o.batch,
              rx->rcvbuf());
  std::printf("counter_overhead_ns: p50 %lld, p99 %lld, max %lld (in every stage sample)\n",
              static_cast<long long>(hdr_value_at_percentile(overhead, 50)),
              static_cast<long long>(hdr_value_at_percentile(overhead, 99)),
              static_cast<long long>(hdr_max(overhead)));
  if (!o.hide_counts) std::printf("datagrams %llu, messages %llu, order messages %llu (warmup %llu excluded), ring-full spins %llu, "
              "stamps out of order %llu\n",
              static_cast<unsigned long long>(r.datagrams), static_cast<unsigned long long>(r.messages),
              static_cast<unsigned long long>(r.order_messages), static_cast<unsigned long long>(o.warmup),
              static_cast<unsigned long long>(r.ring_full_spins), static_cast<unsigned long long>(rec.negative()));
  if (!not_publishable.empty()) {
    std::printf("NOT PUBLISHABLE:");
    for (const auto& why : not_publishable) std::printf(" [%s]", why.c_str());
    std::printf("\n");
  }

  const bool ok = r.failure == nullptr && book_error == li::BookError::kOk;
  std::printf("%-24s %10s %8s %8s %8s %8s %10s\n", "stage (ns)", "count", "p50", "p99", "p99.9", "p99.99", "max");
  FILE* csv = o.csv.empty() ? nullptr : std::fopen(o.csv.c_str(), "a");
  for (std::size_t s = 0; s < kStages; ++s) {
    const hdr_histogram* h = rec.hist(s);
    if (h->total_count == 0) continue;
    const long long p50 = hdr_value_at_percentile(h, 50);
    const long long p99 = hdr_value_at_percentile(h, 99);
    const long long p999 = hdr_value_at_percentile(h, 99.9);
    const long long p9999 = hdr_value_at_percentile(h, 99.99);
    const long long mx = hdr_max(h);
    // A licensed run shows "hidden" (text) or an empty field (CSV), never a
    // number that could be read as a count.
    char count[24] = "hidden";
    if (!o.hide_counts) std::snprintf(count, sizeof count, "%llu", static_cast<unsigned long long>(h->total_count));
    std::printf("%-24s %10s %8lld %8lld %8lld %8lld %10lld\n", kStageName[s], count, p50, p99, p999, p9999, mx);
    if (csv != nullptr) {
      std::fprintf(csv, "%s,%s,%s,%s,%s,%lld,%lld,%lld,%lld,%lld\n", o.label.c_str(), o.mode.c_str(),
                   ok ? "ok" : "failed", kStageName[s], o.hide_counts ? "" : count, p50, p99, p999,
                   p9999, mx);
    }
  }
  if (csv != nullptr) std::fclose(csv);
  hdr_close(overhead);

  if (r.failure != nullptr) {
    if (o.hide_counts) {
      std::printf("FAIL at datagram (hidden): %s (percentiles above cover only what arrived; do not publish them)\n",
                  r.failure);
    } else {
      std::printf("FAIL at datagram %llu: %s (percentiles above cover only what arrived; do not publish them)\n",
                  static_cast<unsigned long long>(r.failed_seq), r.failure);
    }
    return 3;
  }
  if (book_error != li::BookError::kOk) {
    std::printf("FAIL: book rejected an update: %s\n", li::to_string(book_error));
    return 3;
  }
  std::printf("PASS: every datagram in order, every book update accepted\n");
  return 0;
}
