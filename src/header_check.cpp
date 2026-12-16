// Built with -Wconversion -Wsign-conversion (lobwire_strict). Includes every
// public header and instantiates the header-only ring's whole API for a
// trivial, a non-trivial, and a large element type at both paddings, so
// template code is checked too. Not linked into anything.

#include <lobwire/binance/sbe.hpp>
#include <lobwire/feed/datagram.hpp>
#include <lobwire/feed/udp.hpp>
#include <lobwire/hl/decimal.hpp>
#include <lobwire/hl/hex.hpp>
#include <lobwire/hl/messages.hpp>
#include <lobwire/itch/book.hpp>
#include <lobwire/itch/itch.hpp>
#include <lobwire/spsc_ring.hpp>
#include <lobwire/version.hpp>

#include <array>
#include <cstddef>
#include <span>
#include <cstdint>
#include <string>

namespace lobwire::detail_header_check {

template <typename T, std::size_t Cap, std::size_t Pad>
[[maybe_unused]] std::size_t exercise(T v) {
  static SpscRing<T, Cap, Pad> r;
  bool ok = r.try_push(v);
  ok = r.try_emplace(v) && ok;
  if (T* p = r.front()) {
    (void)p;
    r.pop();
  }
  T out{};
  ok = r.try_pop(out) && ok;
  return r.size_approx() + (r.empty() ? 1u : 0u) + r.capacity() + (ok ? 1u : 0u);
}

template std::size_t exercise<std::uint64_t, 1024, 64>(std::uint64_t);
template std::size_t exercise<std::uint64_t, 1024, 128>(std::uint64_t);
template std::size_t exercise<std::string, 2, 64>(std::string);
template std::size_t exercise<std::array<std::uint64_t, 32>, 64, 128>(std::array<std::uint64_t, 32>);

// Instantiates the ITCH decoder and replay loop for every message struct.
struct ItchSink {
  std::uint64_t n = 0;
  template <class T>
  void operator()(const T& m) noexcept {
    n += m.c.timestamp;
  }
};
[[maybe_unused]] std::uint64_t exercise_itch(std::span<const std::byte> file) {
  ItchSink s;
  const itch::ReplayResult r = itch::replay(file, s);
  return s.n + r.messages;
}

// Instantiates Book::apply for every message struct, and every query.
[[maybe_unused]] std::uint64_t exercise_feed(std::span<const std::byte> d) {
  feed::Header h;
  std::uint64_t n = 0;
  const feed::DatagramError e = feed::parse(d, h, [&](std::span<const std::byte> m) { n += m.size(); });
  feed::SequenceTracker t;
  n += static_cast<std::uint64_t>(t.accept(h.seq)) + t.missing() + t.stale() + t.next();
  return n + static_cast<std::uint64_t>(e);
}

[[maybe_unused]] std::uint64_t exercise_itch_book(std::span<const std::byte> file) {
  itch::Book book(itch::BookCapacity{16, 16});
  std::uint64_t errors = 0;
  const itch::ReplayResult r =
      itch::replay(file, [&](const auto& m) { errors += book.apply(m) == itch::BookError::kOk ? 0u : 1u; });
  std::array<itch::LevelView, 4> top{};
  std::uint64_t n = book.depth(1, itch::Side::kBid, top) + book.live_orders() + book.live_levels();
  if (const auto b = book.best(1, itch::Side::kAsk)) n += b->shares;
  if (const auto o = book.order(7)) n += o->shares;
  book.for_each_order(1, itch::Side::kBid, [&](const itch::LevelView& l, const itch::OrderView& o) {
    n += l.shares + o.shares;
  });
  return n + errors + r.messages;
}

}  // namespace lobwire::detail_header_check
