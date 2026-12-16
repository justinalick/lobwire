// Tests for the ITCH book (include/lobwire/itch/book.hpp).
//
// - Hand-built cases for priority, level order, replace, and every error.
// - The committed fixtures, checked against a slow reference model
//   (support/itch_book_model.hpp) after every message.
// - A seeded random stream with invalid operations and tiny capacities,
//   checked against the model after every operation: same error, same state.
// - The order index map against std::unordered_map under heavy collisions.

#include <lobwire/itch/book.hpp>
#include <lobwire/itch/itch.hpp>

#include "support/itch_book_model.hpp"
#include "support/itch_fixtures.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <random>
#include <unordered_map>
#include <vector>

namespace {

using namespace lobwire::itch;
namespace fx = lobwire::itch::fixtures;
using lobwire::itch::testing::BookModel;
using lobwire::itch::testing::rows;

Common at(std::uint16_t locate) { return Common{locate, 0, 0}; }
AddOrder add(std::uint16_t loc, std::uint64_t ref, char side, std::uint32_t shares, Price4 px) {
  return AddOrder{at(loc), ref, side, shares, Symbol{}, px};
}
OrderExecuted exec(std::uint16_t loc, std::uint64_t ref, std::uint32_t n) { return OrderExecuted{at(loc), ref, n, 0}; }
OrderExecutedWithPrice exec_px(std::uint16_t loc, std::uint64_t ref, std::uint32_t n, Price4 px) {
  return OrderExecutedWithPrice{at(loc), ref, n, 0, 'Y', px};
}
OrderCancel cancel(std::uint16_t loc, std::uint64_t ref, std::uint32_t n) { return OrderCancel{at(loc), ref, n}; }
OrderDelete del(std::uint16_t loc, std::uint64_t ref) { return OrderDelete{at(loc), ref}; }
OrderReplace repl(std::uint16_t loc, std::uint64_t old_ref, std::uint64_t new_ref, std::uint32_t n, Price4 px) {
  return OrderReplace{at(loc), old_ref, new_ref, n, px};
}

constexpr BookCapacity kRoomy{1024, 1024};

std::vector<std::uint64_t> refs(const Book& b, std::uint16_t loc, Side s) {
  std::vector<std::uint64_t> out;
  b.for_each_order(loc, s, [&](const LevelView&, const OrderView& o) { out.push_back(o.ref); });
  return out;
}

TEST(ItchBook, LevelsAreBestFirstOnBothSides) {
  Book b(kRoomy);
  for (auto [ref, px] : {std::pair{1, 100}, {2, 300}, {3, 200}}) {
    ASSERT_EQ(b.apply(add(7, static_cast<std::uint64_t>(ref), 'B', 10, static_cast<Price4>(px))), BookError::kOk);
    ASSERT_EQ(b.apply(add(7, static_cast<std::uint64_t>(ref + 10), 'S', 20, static_cast<Price4>(px + 1000))),
              BookError::kOk);
  }
  std::array<LevelView, 5> d{};
  ASSERT_EQ(b.depth(7, Side::kBid, d), 3u);
  EXPECT_EQ(d[0], (LevelView{300, 10, 1}));
  EXPECT_EQ(d[1], (LevelView{200, 10, 1}));
  EXPECT_EQ(d[2], (LevelView{100, 10, 1}));
  ASSERT_EQ(b.depth(7, Side::kAsk, d), 3u);
  EXPECT_EQ(d[0].price, 1100u);
  EXPECT_EQ(d[2].price, 1300u);
  EXPECT_EQ(b.best(7, Side::kBid)->price, 300u);
  EXPECT_FALSE(b.best(8, Side::kBid).has_value());  // other locates untouched
  EXPECT_EQ(b.live_orders(), 6u);
  EXPECT_EQ(b.live_levels(), 6u);
}

TEST(ItchBook, TimePriorityAndPartialFills) {
  Book b(kRoomy);
  ASSERT_EQ(b.apply(add(1, 10, 'S', 100, 500)), BookError::kOk);
  ASSERT_EQ(b.apply(add(1, 11, 'S', 200, 500)), BookError::kOk);
  ASSERT_EQ(b.apply(add(1, 12, 'S', 300, 500)), BookError::kOk);
  EXPECT_EQ(refs(b, 1, Side::kAsk), (std::vector<std::uint64_t>{10, 11, 12}));
  EXPECT_EQ(*b.best(1, Side::kAsk), (LevelView{500, 600, 3}));

  ASSERT_EQ(b.apply(exec(1, 10, 40)), BookError::kOk);       // partial: keeps its place
  EXPECT_EQ(refs(b, 1, Side::kAsk), (std::vector<std::uint64_t>{10, 11, 12}));
  ASSERT_EQ(b.apply(cancel(1, 11, 200)), BookError::kOk);    // full cancel removes it
  EXPECT_EQ(refs(b, 1, Side::kAsk), (std::vector<std::uint64_t>{10, 12}));
  ASSERT_EQ(b.apply(exec_px(1, 12, 300, 999)), BookError::kOk);  // C: price ignored
  EXPECT_EQ(refs(b, 1, Side::kAsk), (std::vector<std::uint64_t>{10}));
  EXPECT_EQ(*b.best(1, Side::kAsk), (LevelView{500, 60, 1}));
  ASSERT_EQ(b.apply(del(1, 10)), BookError::kOk);
  EXPECT_FALSE(b.best(1, Side::kAsk).has_value());
  EXPECT_EQ(b.live_orders(), 0u);
  EXPECT_EQ(b.live_levels(), 0u);
}

TEST(ItchBook, ReplaceLosesPriorityAndKeepsSide) {
  Book b(kRoomy);
  ASSERT_EQ(b.apply(add(3, 1, 'B', 100, 700)), BookError::kOk);
  ASSERT_EQ(b.apply(add(3, 2, 'B', 100, 700)), BookError::kOk);
  // Same price: the new reference goes to the back of the queue.
  ASSERT_EQ(b.apply(repl(3, 1, 5, 50, 700)), BookError::kOk);
  EXPECT_EQ(refs(b, 3, Side::kBid), (std::vector<std::uint64_t>{2, 5}));
  EXPECT_FALSE(b.order(1).has_value());
  EXPECT_EQ(*b.order(5), (OrderView{5, 3, Side::kBid, 50, 700}));
  // New price: a new level; the old one keeps its other order.
  ASSERT_EQ(b.apply(repl(3, 5, 6, 80, 800)), BookError::kOk);
  EXPECT_EQ(*b.best(3, Side::kBid), (LevelView{800, 80, 1}));
  EXPECT_EQ(refs(b, 3, Side::kBid), (std::vector<std::uint64_t>{6, 2}));
}

TEST(ItchBook, ErrorsLeaveTheBookUnchanged) {
  Book b(kRoomy);
  ASSERT_EQ(b.apply(add(2, 1, 'B', 100, 700)), BookError::kOk);
  ASSERT_EQ(b.apply(add(2, 2, 'S', 100, 800)), BookError::kOk);
  const auto bid = rows(b, 2, Side::kBid);
  const auto ask = rows(b, 2, Side::kAsk);

  EXPECT_EQ(b.apply(add(2, 3, 'X', 1, 1)), BookError::kBadSide);
  EXPECT_EQ(b.apply(add(2, 1, 'S', 1, 900)), BookError::kDuplicateOrder);
  EXPECT_EQ(b.apply(exec(2, 99, 1)), BookError::kUnknownOrder);
  EXPECT_EQ(b.apply(exec(4, 1, 1)), BookError::kLocateMismatch);
  EXPECT_EQ(b.apply(exec(2, 1, 101)), BookError::kOverfill);
  EXPECT_EQ(b.apply(cancel(2, 1, 101)), BookError::kOverfill);
  EXPECT_EQ(b.apply(del(2, 99)), BookError::kUnknownOrder);
  EXPECT_EQ(b.apply(del(4, 1)), BookError::kLocateMismatch);
  EXPECT_EQ(b.apply(repl(2, 99, 5, 1, 1)), BookError::kUnknownOrder);
  EXPECT_EQ(b.apply(repl(4, 1, 5, 1, 1)), BookError::kLocateMismatch);
  EXPECT_EQ(b.apply(repl(2, 1, 2, 1, 1)), BookError::kDuplicateOrder);  // new ref is live
  EXPECT_EQ(b.apply(repl(2, 1, 1, 1, 1)), BookError::kDuplicateOrder);  // new ref is the old one

  EXPECT_EQ(rows(b, 2, Side::kBid), bid);
  EXPECT_EQ(rows(b, 2, Side::kAsk), ask);
  EXPECT_EQ(b.live_orders(), 2u);
  EXPECT_EQ(b.live_levels(), 2u);
}

TEST(ItchBook, CapacityErrors) {
  Book b(BookCapacity{3, 2});
  ASSERT_EQ(b.apply(add(1, 1, 'B', 1, 100)), BookError::kOk);
  ASSERT_EQ(b.apply(add(1, 2, 'B', 1, 200)), BookError::kOk);
  EXPECT_EQ(b.apply(add(1, 3, 'B', 1, 300)), BookError::kLevelPoolFull);
  ASSERT_EQ(b.apply(add(1, 3, 'B', 1, 200)), BookError::kOk);  // existing level: fits
  EXPECT_EQ(b.apply(add(1, 4, 'B', 1, 200)), BookError::kOrderPoolFull);
  // Replace to a new price needs a level: refused while order 2 shares its level...
  EXPECT_EQ(b.apply(repl(1, 2, 9, 1, 300)), BookError::kLevelPoolFull);
  // ...but order 1 is alone at 100, so replacing it frees that level first.
  ASSERT_EQ(b.apply(repl(1, 1, 9, 1, 300)), BookError::kOk);
  EXPECT_EQ(b.best(1, Side::kBid)->price, 300u);
  EXPECT_EQ(b.live_levels(), 2u);
}

TEST(ItchBook, ZeroCapacityRefusesEverything) {
  Book b(BookCapacity{0, 0});
  EXPECT_EQ(b.apply(add(1, 1, 'B', 1, 100)), BookError::kOrderPoolFull);
  Book c(BookCapacity{1, 0});
  EXPECT_EQ(c.apply(add(1, 1, 'B', 1, 100)), BookError::kLevelPoolFull);
}

TEST(ItchBook, ExtremeValues) {
  Book b(kRoomy);
  constexpr std::uint64_t kMaxRef = ~std::uint64_t{0};
  ASSERT_EQ(b.apply(add(65535, kMaxRef, 'S', 0xffffffffu, 0xffffffffu)), BookError::kOk);
  ASSERT_EQ(b.apply(add(65535, 0, 'S', 0xffffffffu, 0xffffffffu)), BookError::kOk);  // ref 0 is a valid key
  EXPECT_EQ(*b.best(65535, Side::kAsk), (LevelView{0xffffffffu, 2ull * 0xffffffffu, 2}));
  ASSERT_EQ(b.apply(exec(65535, kMaxRef, 0xfffffffeu)), BookError::kOk);
  ASSERT_EQ(b.apply(cancel(65535, kMaxRef, 1)), BookError::kOk);
  ASSERT_EQ(b.apply(del(65535, 0)), BookError::kOk);
  EXPECT_EQ(b.live_orders(), 0u);
}

// --- Against the reference model ------------------------------------------

void expect_same(const Book& b, const BookModel& m, std::uint16_t loc, Side s, const char* where) {
  ASSERT_EQ(rows(b, loc, s), m.rows(loc, s)) << where << " locate " << loc << " side " << int(s);
}

void expect_same_everywhere(const Book& b, const BookModel& m) {
  for (const auto& [loc, s] : m.touched()) expect_same(b, m, loc, s, "full check");
  ASSERT_EQ(b.live_orders(), m.live_orders());
  ASSERT_EQ(b.live_levels(), m.live_levels());
}

TEST(ItchBook, FixturesMatchModelAfterEveryMessage) {
  const auto msgs = fx::load_messages(LOBWIRE_FIXTURE_DIR "/itch");
  const BookCapacity cap{100000, 100000};
  Book b(cap);
  BookModel m(cap);
  std::size_t book_msgs = 0;
  for (const auto& raw : msgs) {
    const Error e = decode(raw, [&](const auto& msg) {
      const BookError got = b.apply(msg);
      const BookError want = m.apply(msg);
      ASSERT_EQ(got, BookError::kOk) << to_string(got);
      ASSERT_EQ(want, BookError::kOk);
      const std::uint16_t loc = msg.c.stock_locate;
      expect_same(b, m, loc, Side::kBid, "fixture");
      expect_same(b, m, loc, Side::kAsk, "fixture");
      ++book_msgs;
    });
    ASSERT_EQ(e, Error::kOk);
  }
  expect_same_everywhere(b, m);
  EXPECT_EQ(book_msgs, msgs.size());
  EXPECT_GT(b.live_orders(), 0u);  // the fixture day ends with resting orders
}

// Random operations on a few locates and prices, with references drawn from
// a small range so duplicates, unknown references and wrong locates happen
// often; tiny pools so both capacity errors happen too.
TEST(ItchBook, RandomStreamMatchesModel) {
  for (std::uint32_t seed = 1; seed <= 6; ++seed) {
    const BookCapacity cap{seed % 2 == 0 ? 48u : 400u, seed % 3 == 0 ? 10u : 300u};
    Book b(cap);
    BookModel m(cap);
    std::mt19937_64 rng(seed);
    auto pick = [&](std::uint64_t n) { return std::uniform_int_distribution<std::uint64_t>(0, n - 1)(rng); };
    std::array<std::size_t, 8> errors{};
    for (int i = 0; i < 60000; ++i) {
      const auto loc = static_cast<std::uint16_t>(pick(3));
      const std::uint64_t ref = pick(160);
      const auto px = static_cast<Price4>(1000 + 100 * pick(12));
      const auto n = static_cast<std::uint32_t>(pick(400));
      BookError got{};
      BookError want{};
      switch (pick(8)) {
        case 0:
        case 1: {
          const char side = pick(50) == 0 ? 'Z' : (pick(2) == 0 ? 'B' : 'S');
          const auto msg = add(loc, ref, side, n, px);
          got = b.apply(msg);
          want = m.apply(msg);
          break;
        }
        case 2: {
          const auto msg = exec(loc, ref, n / 4);
          got = b.apply(msg);
          want = m.apply(msg);
          break;
        }
        case 3: {
          const auto msg = exec_px(loc, ref, n / 4, px);
          got = b.apply(msg);
          want = m.apply(msg);
          break;
        }
        case 4: {
          const auto msg = cancel(loc, ref, n / 4);
          got = b.apply(msg);
          want = m.apply(msg);
          break;
        }
        case 5: {
          const auto msg = del(loc, ref);
          got = b.apply(msg);
          want = m.apply(msg);
          break;
        }
        default: {
          const auto msg = repl(loc, ref, pick(160), n, px);
          got = b.apply(msg);
          want = m.apply(msg);
          break;
        }
      }
      ASSERT_EQ(got, want) << "seed " << seed << " op " << i << ": " << to_string(got) << " vs " << to_string(want);
      ++errors[static_cast<std::size_t>(got)];
      expect_same(b, m, loc, Side::kBid, "random");
      expect_same(b, m, loc, Side::kAsk, "random");
      ASSERT_EQ(b.live_orders(), m.live_orders()) << "seed " << seed << " op " << i;
      ASSERT_EQ(b.live_levels(), m.live_levels()) << "seed " << seed << " op " << i;
    }
    expect_same_everywhere(b, m);
    // Every outcome must have happened, or the stream is not testing it.
    EXPECT_GT(errors[static_cast<std::size_t>(BookError::kOk)], 1000u) << seed;
    EXPECT_GT(errors[static_cast<std::size_t>(BookError::kDuplicateOrder)], 0u) << seed;
    EXPECT_GT(errors[static_cast<std::size_t>(BookError::kUnknownOrder)], 0u) << seed;
    EXPECT_GT(errors[static_cast<std::size_t>(BookError::kLocateMismatch)], 0u) << seed;
    EXPECT_GT(errors[static_cast<std::size_t>(BookError::kOverfill)], 0u) << seed;
    EXPECT_GT(errors[static_cast<std::size_t>(BookError::kBadSide)], 0u) << seed;
    if (cap.max_orders == 48) {
      EXPECT_GT(errors[static_cast<std::size_t>(BookError::kOrderPoolFull)], 0u) << seed;
    }
    if (cap.max_levels == 10) {
      EXPECT_GT(errors[static_cast<std::size_t>(BookError::kLevelPoolFull)], 0u) << seed;
    }
  }
}

// The index map under heavy collisions: a small table, keys that share low
// bits, and long runs of inserts and erases, against std::unordered_map.
TEST(ItchBook, IndexMapMatchesUnorderedMap) {
  constexpr std::uint32_t kMax = 64;
  detail::IndexMap map(kMax);
  std::unordered_map<std::uint64_t, std::uint32_t> ref;
  std::mt19937_64 rng(42);
  for (int i = 0; i < 200000; ++i) {
    const std::uint64_t key = (rng() % 256) << (rng() % 2 == 0 ? 0 : 40);
    const bool present = ref.count(key) != 0;
    if (present && rng() % 2 == 0) {
      map.erase(key);
      ref.erase(key);
    } else if (!present && ref.size() < kMax) {
      const auto v = static_cast<std::uint32_t>(i);
      map.insert(key, v);
      ref[key] = v;
    }
    const std::uint64_t probe = (rng() % 256) << (rng() % 2 == 0 ? 0 : 40);
    const auto it = ref.find(probe);
    ASSERT_EQ(map.find(probe), it == ref.end() ? detail::kNil : it->second) << "step " << i;
  }
  for (const auto& [k, v] : ref) ASSERT_EQ(map.find(k), v);
}

}  // namespace
