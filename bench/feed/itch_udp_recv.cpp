// v0.5 replay receiver check: receives lobwire datagrams from
// lobwire_itch_udp_send, checks sequence and framing, decodes every ITCH
// message, and optionally applies it to a Book. Exits non-zero on the first
// gap, stale datagram, framing or decode error, or book error, so a run that
// lost data cannot pass. Per-stage latency is the step 5 harness, not this.
//
// Usage: lobwire_itch_udp_recv [--host 127.0.0.1] [--port 0] [--book]
//          [--rcvbuf BYTES] [--batch 64] [--cpu K] [--timeout-s 30]
//   With --port 0 the kernel picks the port; it is printed on the first line
//   ("listening on port N") so a script can start the sender.

#include <lobwire/feed/udp.hpp>
#include <lobwire/itch/book.hpp>
#include <lobwire/itch/itch.hpp>

#include <pthread.h>
#include <sched.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace {

namespace feed = lobwire::feed;
namespace li = lobwire::itch;

[[noreturn]] void usage(const char* why) {
  std::fprintf(stderr, "lobwire_itch_udp_recv: %s\n", why);
  std::exit(1);
}

int fail(const char* what, std::uint64_t datagram) {
  std::printf("FAIL at datagram %llu: %s\n", static_cast<unsigned long long>(datagram), what);
  return 3;
}

}  // namespace

int main(int argc, char** argv) {
  feed::UdpReceiver::Options ro;
  bool use_book = false;
  int cpu = -1;
  int timeout_s = 30;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) usage((a + " needs a value").c_str());
      return argv[++i];
    };
    if (a == "--host") {
      ro.ipv4 = next();
    } else if (a == "--port") {
      ro.port = static_cast<std::uint16_t>(std::atoi(next().c_str()));
    } else if (a == "--book") {
      use_book = true;
    } else if (a == "--rcvbuf") {
      ro.rcvbuf = std::atoi(next().c_str());
    } else if (a == "--batch") {
      ro.batch = std::strtoull(next().c_str(), nullptr, 10);
    } else if (a == "--cpu") {
      cpu = std::atoi(next().c_str());
    } else if (a == "--timeout-s") {
      timeout_s = std::atoi(next().c_str());
    } else {
      usage(("unknown argument " + a).c_str());
    }
  }
  ro.max_datagram = feed::kMaxDatagram;
  std::string err;
  auto rx = feed::UdpReceiver::open(ro, err);
  if (!rx) usage(err.c_str());
  if (cpu >= 0) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof(set), &set) != 0) usage("cannot pin");
  }
  std::printf("listening on port %u (rcvbuf granted %d bytes)\n", rx->port(), rx->rcvbuf());
  std::fflush(stdout);

  std::unique_ptr<li::Book> book;
  if (use_book) book = std::make_unique<li::Book>(li::BookCapacity{1u << 22, 1u << 21, 0});

  feed::SequenceTracker seq;
  std::uint64_t messages = 0;
  std::uint64_t unknown = 0;
  bool ended = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_s);
  std::uint64_t idle = 0;
  while (!ended) {
    const int n = rx->poll();
    if (n < 0) return fail(std::strerror(-n), seq.next());
    if (n == 0) {
      // Check the clock only now and then: the loop is a busy poll.
      if (++idle % 4096 == 0 && std::chrono::steady_clock::now() > deadline) return fail("timed out", seq.next());
      continue;
    }
    for (int i = 0; i < n && !ended; ++i) {
      feed::Header h;
      li::Error decode_error = li::Error::kOk;
      li::BookError book_error = li::BookError::kOk;
      const feed::DatagramError e = feed::parse(rx->datagram(static_cast<std::size_t>(i)), h,
                                                [&](std::span<const std::byte> m) {
                                                  const li::Error de = li::decode(m, [&](const auto& msg) {
                                                    if (book) {
                                                      const li::BookError be = book->apply(msg);
                                                      if (book_error == li::BookError::kOk) book_error = be;
                                                    }
                                                  });
                                                  if (de == li::Error::kUnknownType) {
                                                    ++unknown;
                                                  } else if (de != li::Error::kOk) {
                                                    if (decode_error == li::Error::kOk) decode_error = de;
                                                  } else {
                                                    ++messages;
                                                  }
                                                });
      if (e != feed::DatagramError::kOk) return fail(feed::to_string(e), seq.next());
      if (seq.accept(h.seq) != feed::SequenceTracker::Result::kInOrder) {
        std::printf("FAIL: sequence break at datagram %llu (missing %llu, stale %llu)\n",
                    static_cast<unsigned long long>(h.seq), static_cast<unsigned long long>(seq.missing()),
                    static_cast<unsigned long long>(seq.stale()));
        return 3;
      }
      if (decode_error != li::Error::kOk) return fail(li::to_string(decode_error), h.seq);
      if (book_error != li::BookError::kOk) return fail(li::to_string(book_error), h.seq);
      ended = (h.flags & feed::kFlagEnd) != 0;
    }
  }
  std::printf("PASS: %llu datagrams in order, %llu messages decoded, %llu of unknown type%s\n",
              static_cast<unsigned long long>(seq.next()), static_cast<unsigned long long>(messages),
              static_cast<unsigned long long>(unknown), book ? ", every book update accepted" : "");
  return 0;
}
