// lobwire's ITCH book against bbalouki/itchcpp v1.6.4's BookManager
// (reference/itch_book_itchcpp.hpp), an independent implementation: after
// replaying the same BinaryFILE, every level of every touched book must
// match (price, total shares, order count), best first.
//
// Streams are valid ones only: itchcpp ignores invalid operations instead of
// reporting them, so on invalid input the two are expected to differ. The
// error behavior is covered against the reference model in itch_book_test.

#include <lobwire/itch/book.hpp>
#include <lobwire/itch/itch.hpp>

#include "itch_book_itchcpp.hpp"
#include "support/itch_fixtures.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <set>
#include <vector>

namespace {

using namespace lobwire::itch;
namespace fx = lobwire::itch::fixtures;

// Replays file into both books and compares every level of every locate
// that any message touched.
void expect_same_books(const fx::Bytes& file, std::uint32_t capacity) {
  Book mine(BookCapacity{capacity, capacity});
  std::set<std::uint16_t> locates;
  std::uint64_t errors = 0;
  const ReplayResult r = replay(file, [&](const auto& m) {
    errors += mine.apply(m) == BookError::kOk ? 0u : 1u;
    locates.insert(m.c.stock_locate);
  });
  ASSERT_TRUE(r.ok()) << to_string(r.error);
  ASSERT_EQ(errors, 0u) << "the stream must be valid for this comparison";

  reference::ItchcppBooks theirs;
  ASSERT_EQ(theirs.replay(file), r.messages);

  std::size_t levels = 0;
  for (std::uint16_t loc : locates) {
    for (Side s : {Side::kBid, Side::kAsk}) {
      std::vector<LevelView> got;
      mine.for_each_order(loc, s, [&](const LevelView& l, const OrderView&) {
        if (got.empty() || got.back().price != l.price) got.push_back(l);
      });
      ASSERT_EQ(got, theirs.depth(loc, s)) << "locate " << loc << " side " << int(s);
      levels += got.size();
    }
  }
  EXPECT_GT(levels, 0u);
}

TEST(ItchBookDifferential, FixturesMatchItchcpp) {
  const auto msgs = fx::load_messages(LOBWIRE_FIXTURE_DIR "/itch");
  expect_same_books(fx::to_binaryfile(msgs), 100000);
}

// --- A long valid stream, encoded here --------------------------------------

struct Writer {
  fx::Bytes out;
  void be(std::uint64_t v, int n) {
    for (int i = n - 1; i >= 0; --i) out.push_back(static_cast<std::byte>(v >> (8 * i)));
  }
  void ch(char c) { out.push_back(static_cast<std::byte>(c)); }
  // Length prefix, type, locate, tracking number, timestamp.
  void head(std::uint16_t len, char type, std::uint16_t locate, std::uint64_t ts) {
    be(len, 2);
    ch(type);
    be(locate, 2);
    be(0, 2);
    be(ts, 6);
  }
};

fx::Bytes random_valid_stream(std::uint64_t seed, int ops) {
  struct Live {
    std::uint64_t ref;
    std::uint16_t locate;
    std::uint32_t shares;
    Price4 price;
  };
  std::mt19937_64 rng(seed);
  auto pick = [&](std::uint64_t n) { return std::uniform_int_distribution<std::uint64_t>(0, n - 1)(rng); };
  std::vector<Live> live;
  std::uint64_t next_ref = 1;
  std::uint64_t ts = 0;
  Writer w;
  for (int i = 0; i < ops; ++i) {
    ts += 1 + pick(1000);
    const std::uint64_t r = pick(100);
    if (r < 45 || live.empty()) {
      const auto loc = static_cast<std::uint16_t>(1 + pick(5));
      const char side = pick(2) == 0 ? 'B' : 'S';
      // Wide price range: many levels, new levels deep in the book too.
      const auto px = static_cast<Price4>(side == 'B' ? 500000 - 100 * pick(300) : 500100 + 100 * pick(300));
      const auto shares = static_cast<std::uint32_t>(1 + pick(5000));
      const bool mpid = pick(5) == 0;
      w.head(mpid ? 40 : 36, mpid ? 'F' : 'A', loc, ts);
      w.be(next_ref, 8);
      w.ch(side);
      w.be(shares, 4);
      for (char c : {'S', 'Y', 'M', ' ', ' ', ' ', ' ', ' '}) w.ch(c);
      w.be(px, 4);
      if (mpid) {
        for (char c : {'M', 'P', 'I', 'D'}) w.ch(c);
      }
      live.push_back(Live{next_ref, loc, shares, px});
      next_ref += 1 + pick(3);
      continue;
    }
    const std::size_t k = static_cast<std::size_t>(pick(live.size()));
    Live& o = live[k];
    if (r < 75) {  // execute, execute with price, or cancel: part or all
      const auto n = static_cast<std::uint32_t>(1 + pick(o.shares));
      const std::uint64_t kind = pick(3);
      if (kind == 0) {
        w.head(31, 'E', o.locate, ts);
        w.be(o.ref, 8);
        w.be(n, 4);
        w.be(ts, 8);
      } else if (kind == 1) {
        w.head(36, 'C', o.locate, ts);
        w.be(o.ref, 8);
        w.be(n, 4);
        w.be(ts, 8);
        w.ch('Y');
        w.be(o.price + 100, 4);  // execution price: must not move the order
      } else {
        w.head(23, 'X', o.locate, ts);
        w.be(o.ref, 8);
        w.be(n, 4);
      }
      o.shares -= n;
    } else if (r < 88) {
      w.head(19, 'D', o.locate, ts);
      w.be(o.ref, 8);
      o.shares = 0;
    } else {
      const auto shares = static_cast<std::uint32_t>(1 + pick(5000));
      const auto px = static_cast<Price4>(o.price + 100 * pick(5) - 200);
      w.head(35, 'U', o.locate, ts);
      w.be(o.ref, 8);
      w.be(next_ref, 8);
      w.be(shares, 4);
      w.be(px, 4);
      live.push_back(Live{next_ref, o.locate, shares, px});
      next_ref += 1 + pick(3);
      live[k].shares = 0;
    }
    if (live[k].shares == 0) {
      live[k] = live.back();
      live.pop_back();
    }
  }
  w.be(0, 2);  // end of session
  return w.out;
}

TEST(ItchBookDifferential, LongRandomStreamsMatchItchcpp) {
  for (std::uint64_t seed = 1; seed <= 3; ++seed) {
    SCOPED_TRACE(seed);
    expect_same_books(random_valid_stream(seed, 150000), 1u << 18);
  }
}

}  // namespace
