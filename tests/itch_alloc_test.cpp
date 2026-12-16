// Hot-path allocation test for the ITCH 5.0 decoder and replay loop:
// replaying every committed fixture message, and rejecting malformed input,
// calls operator new zero times.

#include <lobwire/itch/book.hpp>
#include <lobwire/itch/itch.hpp>

#include "support/counting_new.hpp"
#include "support/itch_fixtures.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

namespace {

using namespace lobwire::itch;
namespace fx = lobwire::itch::fixtures;

struct Sum {
  std::uint64_t acc = 0;
  template <class T>
  void operator()(const T& m) noexcept {
    acc += m.c.timestamp;
  }
};

TEST(ItchAlloc, ReplayAllocatesNothing) {
  const auto msgs = fx::load_messages(LOBWIRE_FIXTURE_DIR "/itch");
  const fx::Bytes good = fx::to_binaryfile(msgs);
  fx::Bytes bad = good;
  bad[2 + msgs[0].size() + 2] = std::byte{0xfe};  // second message: unknown type
  bad.resize(bad.size() - 5);                          // and a truncated tail
  Sum s;

  const std::uint64_t before = lobwire::testing::allocation_count();
  const ReplayResult a = replay(good, s);
  const ReplayResult b = replay(bad, s);
  const Error c = decode(std::span(good).subspan(2, 3), s);
  const std::uint64_t after = lobwire::testing::allocation_count();

  EXPECT_EQ(after - before, 0u);
  EXPECT_TRUE(a.ok());
  EXPECT_EQ(a.messages, msgs.size());
  EXPECT_EQ(b.error, Error::kTruncated);
  EXPECT_EQ(b.unknown, 1u);
  EXPECT_EQ(c, Error::kLengthMismatch);
  EXPECT_NE(s.acc, 0u);
}

// The book allocates in its constructor only. Replaying the fixtures into it,
// querying it, and hitting every error path calls operator new zero times.
TEST(ItchAlloc, BookUpdatesAndQueriesAllocateNothing) {
  const auto msgs = fx::load_messages(LOBWIRE_FIXTURE_DIR "/itch");
  const fx::Bytes file = fx::to_binaryfile(msgs);
  Book book(BookCapacity{4096, 4096});
  Book tiny(BookCapacity{1, 1});
  std::uint64_t errors = 0;
  std::array<LevelView, 8> top{};
  std::uint64_t seen = 0;

  const std::uint64_t before = lobwire::testing::allocation_count();
  const ReplayResult r = replay(file, [&](const auto& m) {
    errors += book.apply(m) == BookError::kOk ? 0u : 1u;
    (void)tiny.apply(m);  // mostly pool-full and unknown-order errors
    seen += book.depth(m.c.stock_locate, Side::kBid, top);
    if (const auto b = book.best(m.c.stock_locate, Side::kAsk)) seen += b->orders;
  });
  book.for_each_order(1, Side::kBid, [&](const LevelView& l, const OrderView& o) { seen += l.orders + o.shares; });
  const std::uint64_t after = lobwire::testing::allocation_count();

  EXPECT_EQ(after - before, 0u);
  EXPECT_TRUE(r.ok());
  EXPECT_EQ(errors, 0u);
  EXPECT_GT(book.live_orders(), 0u);
  EXPECT_GT(seen, 0u);
}

}  // namespace
