// v0.5 replay sender: sends a BinaryFILE (or the committed synthetic
// fixtures) as lobwire datagrams over UDP on a fixed timetable.
//
// Datagram i is due at t0_i = start + i * period, in counter ticks
// (bench/latency/clock.hpp). The sender spins until t0_i, writes seq = i and
// t0 = t0_i into the header, and sends. t0 is the intended time, not the
// actual one: a sender that falls behind still stamps the time it should have
// sent, so the receiver's latency from t0 counts the backlog (coordinated
// omission; docs/FEED.md). Lateness is reported here too.
//
// Everything is packed before the timed loop; the loop only stamps, spins and
// calls send(2).
//
// Usage: lobwire_itch_udp_send (--file F | --fixtures) --port P [--host 127.0.0.1]
//          [--rate DATAGRAMS_PER_S] [--max-bytes 1472] [--max-messages 65535]
//          [--cpu K] [--max-file-bytes N] [--start-delay-ms 200]
//   --rate 0 sends back to back (t0 = the time each send starts).

#include "../latency/clock.hpp"

#include <lobwire/feed/udp.hpp>

#include "support/itch_fixtures.hpp"

#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

namespace feed = lobwire::feed;
namespace lat = lobwire::latency;

struct Options {
  std::string file;
  bool fixtures = false;
  std::string host = "127.0.0.1";
  int port = -1;
  double rate = 0;
  std::size_t max_bytes = 1472;  // one Ethernet-MTU UDP payload: 1500 - 20 IP - 8 UDP
  std::size_t max_messages = 65535;
  int cpu = -1;
  std::uint64_t max_file_bytes = UINT64_MAX;
  unsigned start_delay_ms = 200;
};

[[noreturn]] void usage(const char* why) {
  std::fprintf(stderr, "lobwire_itch_udp_send: %s\n", why);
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
    if (a == "--file") {
      o.file = next();
    } else if (a == "--fixtures") {
      o.fixtures = true;
    } else if (a == "--host") {
      o.host = next();
    } else if (a == "--port") {
      o.port = std::atoi(next().c_str());
    } else if (a == "--rate") {
      o.rate = std::strtod(next().c_str(), nullptr);
    } else if (a == "--max-bytes") {
      o.max_bytes = std::strtoull(next().c_str(), nullptr, 10);
    } else if (a == "--max-messages") {
      o.max_messages = std::strtoull(next().c_str(), nullptr, 10);
    } else if (a == "--cpu") {
      o.cpu = std::atoi(next().c_str());
    } else if (a == "--max-file-bytes") {
      o.max_file_bytes = std::strtoull(next().c_str(), nullptr, 10);
    } else if (a == "--start-delay-ms") {
      o.start_delay_ms = static_cast<unsigned>(std::strtoul(next().c_str(), nullptr, 10));
    } else {
      usage(("unknown argument " + a).c_str());
    }
  }
  if (o.port <= 0 || o.port > 65535) usage("--port 1..65535 is required");
  if (o.fixtures == !o.file.empty()) usage("give exactly one of --file and --fixtures");
  if (o.rate < 0 || !std::isfinite(o.rate)) usage("--rate must be >= 0");
  return o;
}

std::vector<std::byte> load(const Options& o) {
  if (o.fixtures) return lobwire::itch::fixtures::to_binaryfile(lobwire::itch::fixtures::load_messages(LOBWIRE_FIXTURE_DIR "/itch"));
  std::ifstream in(o.file, std::ios::binary);
  if (!in) usage(("cannot open " + o.file).c_str());
  in.seekg(0, std::ios::end);
  const auto size = static_cast<std::uint64_t>(in.tellg());
  in.seekg(0);
  std::vector<std::byte> bytes(static_cast<std::size_t>(std::min(size, o.max_file_bytes)));
  in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  // A cap can cut the last message: keep whole messages only.
  std::size_t pos = 0;
  while (pos + 2 <= bytes.size()) {
    const std::size_t len = (std::size_t{std::to_integer<std::uint8_t>(bytes[pos])} << 8) |
                            std::to_integer<std::uint8_t>(bytes[pos + 1]);
    if (len == 0 || pos + 2 + len > bytes.size()) break;
    pos += 2 + len;
  }
  if (pos + 2 <= bytes.size() && bytes[pos] == std::byte{0} && bytes[pos + 1] == std::byte{0}) pos += 2;
  bytes.resize(pos);
  return bytes;
}

bool pin(int cpu) {
  if (cpu < 0) return false;
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
}

}  // namespace

int main(int argc, char** argv) {
  const Options o = parse_args(argc, argv);
  if (!lat::invariant_counter()) std::fprintf(stderr, "warning: no invariant counter; t0 is unreliable\n");
  const std::vector<std::byte> file = load(o);
  feed::Packed packed;
  std::string err;
  if (!feed::pack_binaryfile(file, o.max_bytes, o.max_messages, packed, err)) usage(err.c_str());
  auto tx = feed::UdpSender::open(o.host, static_cast<std::uint16_t>(o.port), err);
  if (!tx) usage(err.c_str());
  const bool pinned = pin(o.cpu);
  const lat::Calibration cal = lat::calibrate();

  const std::uint64_t period =
      o.rate > 0 ? static_cast<std::uint64_t>(std::llround(cal.ticks_per_ns * 1e9 / o.rate)) : 0;
  const std::size_t n = packed.datagrams();
  std::uint64_t late = 0;          // sends that started a whole period or more after t0
  std::uint64_t max_late_ticks = 0;
  int send_error = 0;
  std::size_t sent = 0;

  const std::uint64_t start = lat::ticks() + static_cast<std::uint64_t>(cal.ticks_per_ns * 1e6 * o.start_delay_ms);
  while (lat::ticks() < start) {
  }
  const std::uint64_t first = lat::ticks();
  for (std::size_t i = 0; i < n; ++i) {
    std::uint64_t t0 = start + i * period;
    std::uint64_t now = lat::ticks();
    while (now < t0) now = lat::ticks();
    if (period == 0) t0 = now;
    const std::uint64_t behind = now - t0;
    if (period != 0 && behind >= period) ++late;
    max_late_ticks = std::max(max_late_ticks, behind);
    feed::stamp(packed.datagram(i), i, t0);
    if ((send_error = tx->send(packed.datagram(i))) != 0) break;
    ++sent;
  }
  const std::uint64_t last = lat::ticks();

  char rate_buf[64];
  std::snprintf(rate_buf, sizeof rate_buf, "%.0f datagrams/s", o.rate);
  const std::string rate_text = rate_buf;
  const double secs = static_cast<double>(last - first) / cal.ticks_per_ns / 1e9;
  std::printf("sent %zu of %zu datagrams (%llu messages, the last is the end of stream) in %.3f s: %.0f datagrams/s\n",
              sent, n, static_cast<unsigned long long>(packed.messages()), secs,
              secs > 0 ? static_cast<double>(sent) / secs : 0.0);
  std::printf("timetable: %s; late by a period or more: %llu; max lateness %.0f ns\n",
              period == 0 ? "none (back to back)" : rate_text.c_str(),
              static_cast<unsigned long long>(late), static_cast<double>(max_late_ticks) / cal.ticks_per_ns);
  std::printf("counter: %s, %.4f ticks/ns; pinned: %s\n", lat::counter_name(), cal.ticks_per_ns,
              pinned ? std::to_string(o.cpu).c_str() : "no");
  if (send_error != 0) {
    std::fprintf(stderr, "send failed at datagram %zu: %s\n", sent, std::strerror(send_error));
    return 2;
  }
  return 0;
}
