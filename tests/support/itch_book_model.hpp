// A slow, obviously correct ITCH book used as the oracle for
// include/lobwire/itch/book.hpp: std::map price levels, std::deque queues, a
// std::unordered_map from reference to order. Same semantics and the same
// error for the same input, checked in the same order. Test code only; it
// allocates freely.

#pragma once

#include <lobwire/itch/book.hpp>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace lobwire::itch::testing {

class BookModel {
 public:
  explicit BookModel(BookCapacity cap) : cap_(cap) {}

  BookError apply(const AddOrder& m) { return add(m.c.stock_locate, m.order_ref, m.side, m.shares, m.price); }
  BookError apply(const AddOrderMpid& m) { return add(m.c.stock_locate, m.order_ref, m.side, m.shares, m.price); }
  BookError apply(const OrderExecuted& m) { return reduce(m.c.stock_locate, m.order_ref, m.executed_shares); }
  BookError apply(const OrderExecutedWithPrice& m) {
    return reduce(m.c.stock_locate, m.order_ref, m.executed_shares);
  }
  BookError apply(const OrderCancel& m) { return reduce(m.c.stock_locate, m.order_ref, m.cancelled_shares); }
  BookError apply(const OrderDelete& m) { return remove(m.c.stock_locate, m.order_ref); }
  BookError apply(const OrderReplace& m) {
    return replace(m.c.stock_locate, m.original_order_ref, m.new_order_ref, m.shares, m.price);
  }
  template <class T>
  BookError apply(const T&) {
    return BookError::kOk;
  }

  // Every order of one side: levels best first, time priority within.
  struct Row {
    LevelView level;
    OrderView order;
    friend bool operator==(const Row&, const Row&) = default;
  };
  std::vector<Row> rows(std::uint16_t locate, Side side) const {
    std::vector<Row> out;
    const auto it = sides_.find(key(locate, side));
    if (it == sides_.end()) return out;
    auto emit = [&](const auto& price_and_queue) {
      const auto& [price, queue] = price_and_queue;
      LevelView lv{price, 0, static_cast<std::uint32_t>(queue.size())};
      for (std::uint64_t r : queue) lv.shares += orders_.at(r).shares;
      for (std::uint64_t r : queue) out.push_back(Row{lv, orders_.at(r)});
    };
    if (side == Side::kBid) {
      std::for_each(it->second.rbegin(), it->second.rend(), emit);
    } else {
      std::for_each(it->second.begin(), it->second.end(), emit);
    }
    return out;
  }

  std::size_t live_orders() const { return orders_.size(); }
  std::size_t live_levels() const {
    std::size_t n = 0;
    for (const auto& [k, levels] : sides_) n += levels.size();
    return n;
  }
  // Every (locate, side) that has held an order, live or not.
  std::vector<std::pair<std::uint16_t, Side>> touched() const {
    std::vector<std::pair<std::uint16_t, Side>> out;
    for (const auto& [k, levels] : sides_) {
      out.emplace_back(static_cast<std::uint16_t>(k >> 1), (k & 1) != 0 ? Side::kAsk : Side::kBid);
    }
    return out;
  }

 private:
  using Levels = std::map<Price4, std::deque<std::uint64_t>>;

  static std::uint32_t key(std::uint16_t locate, Side side) {
    return (std::uint32_t{locate} << 1) | static_cast<std::uint32_t>(side);
  }

  bool level_exists(std::uint16_t locate, Side side, Price4 price) const {
    const auto it = sides_.find(key(locate, side));
    return it != sides_.end() && it->second.count(price) != 0;
  }

  BookError add(std::uint16_t locate, std::uint64_t ref, char side_char, std::uint32_t shares, Price4 price) {
    if (side_char != 'B' && side_char != 'S') return BookError::kBadSide;
    const Side side = side_char == 'B' ? Side::kBid : Side::kAsk;
    if (orders_.count(ref) != 0) return BookError::kDuplicateOrder;
    if (orders_.size() >= cap_.max_orders) return BookError::kOrderPoolFull;
    if (!level_exists(locate, side, price) && live_levels() >= cap_.max_levels) return BookError::kLevelPoolFull;
    insert(locate, ref, side, shares, price);
    return BookError::kOk;
  }

  BookError reduce(std::uint16_t locate, std::uint64_t ref, std::uint32_t n) {
    const auto it = orders_.find(ref);
    if (it == orders_.end()) return BookError::kUnknownOrder;
    if (it->second.locate != locate) return BookError::kLocateMismatch;
    if (n > it->second.shares) return BookError::kOverfill;
    it->second.shares -= n;
    if (it->second.shares == 0) erase(ref);
    return BookError::kOk;
  }

  BookError remove(std::uint16_t locate, std::uint64_t ref) {
    const auto it = orders_.find(ref);
    if (it == orders_.end()) return BookError::kUnknownOrder;
    if (it->second.locate != locate) return BookError::kLocateMismatch;
    erase(ref);
    return BookError::kOk;
  }

  BookError replace(std::uint16_t locate, std::uint64_t old_ref, std::uint64_t new_ref, std::uint32_t shares,
                    Price4 price) {
    const auto it = orders_.find(old_ref);
    if (it == orders_.end()) return BookError::kUnknownOrder;
    const OrderView old = it->second;
    if (old.locate != locate) return BookError::kLocateMismatch;
    if (orders_.count(new_ref) != 0) return BookError::kDuplicateOrder;
    const bool frees = sides_.at(key(locate, old.side)).at(old.price).size() == 1;
    const bool needs = !level_exists(locate, old.side, price);
    if (needs && live_levels() - (frees ? 1 : 0) >= cap_.max_levels) return BookError::kLevelPoolFull;
    erase(old_ref);
    insert(locate, new_ref, old.side, shares, price);
    return BookError::kOk;
  }

  void insert(std::uint16_t locate, std::uint64_t ref, Side side, std::uint32_t shares, Price4 price) {
    orders_[ref] = OrderView{ref, locate, side, shares, price};
    sides_[key(locate, side)][price].push_back(ref);
  }

  void erase(std::uint64_t ref) {
    const OrderView o = orders_.at(ref);
    Levels& levels = sides_.at(key(o.locate, o.side));
    auto& q = levels.at(o.price);
    q.erase(std::find(q.begin(), q.end(), ref));
    if (q.empty()) levels.erase(o.price);
    orders_.erase(ref);
  }

  BookCapacity cap_;
  std::unordered_map<std::uint64_t, OrderView> orders_;
  std::map<std::uint32_t, Levels> sides_;
};

// The same rows read from the real book.
inline std::vector<BookModel::Row> rows(const Book& b, std::uint16_t locate, Side side) {
  std::vector<BookModel::Row> out;
  b.for_each_order(locate, side, [&](const LevelView& l, const OrderView& o) { out.push_back({l, o}); });
  return out;
}

// Structural checks on the real book through its public API, for the given
// (locate, side) pairs. Returns an empty string when every check holds:
//   - levels strictly ordered best first, none empty;
//   - each level's share total and order count equal the sum and count of its
//     orders;
//   - every order sits on its own locate, side and price, and order(ref)
//     returns exactly what the level walk shows;
//   - when pairs covers every (locate, side) that ever held an order, the
//     walked orders and levels add up to live_orders() and live_levels().
inline std::string check_book(const Book& b, const std::vector<std::pair<std::uint16_t, Side>>& pairs,
                              bool pairs_cover_all) {
  std::uint64_t orders = 0;
  std::uint64_t levels = 0;
  std::string err;
  for (const auto& [loc, side] : pairs) {
    bool first = true;
    LevelView cur{};
    std::uint64_t sum = 0;
    std::uint32_t count = 0;
    auto close_level = [&] {
      if (first) return;
      if (count == 0 || count != cur.orders || sum != cur.shares) {
        err = "level total or count mismatch at locate " + std::to_string(loc) + " price " +
              std::to_string(cur.price);
      }
      ++levels;
    };
    b.for_each_order(loc, side, [&](const LevelView& l, const OrderView& o) {
      if (!err.empty()) return;
      if (first || l.price != cur.price) {
        if (!first) {
          close_level();
          const bool ordered = side == Side::kBid ? l.price < cur.price : l.price > cur.price;
          if (!ordered) err = "levels out of order at locate " + std::to_string(loc);
        }
        first = false;
        cur = l;
        sum = 0;
        count = 0;
      }
      sum += o.shares;
      ++count;
      ++orders;
      if (o.locate != loc || o.side != side || o.price != l.price) err = "order on the wrong level";
      const auto found = b.order(o.ref);
      if (!found || *found != o) err = "order(ref) disagrees with the level walk";
    });
    if (err.empty()) close_level();
    if (!err.empty()) return err;
  }
  if (pairs_cover_all && (orders != b.live_orders() || levels != b.live_levels())) {
    return "live counts do not match the walk";
  }
  return {};
}

}  // namespace lobwire::itch::testing
