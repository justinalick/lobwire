// Full-market, order-level (L3) book for Nasdaq TotalView-ITCH 5.0.
//
// Applies the messages that change resting orders: Add Order (A), Add Order
// with MPID (F), Order Executed (E), Order Executed with Price (C), Order
// Cancel (X), Order Delete (D) and Order Replace (U). Every other message type
// is accepted and ignored. One Book holds every stock locate on the feed.
//
// Memory is allocated once, in the constructor, from a fixed capacity. apply()
// and every query never allocate, throw, or lock. Running out of capacity is
// an error the caller sees (kOrderPoolFull, kLevelPoolFull, kLevelSlotsFull),
// never a silent drop.
//
// Structure (docs/ITCH_BOOK.md has the reasoning):
//   - Orders live in a fixed pool, linked by 32-bit indices. An open-addressed
//     map (linear probing, backward-shift deletion) finds an order by its
//     reference number.
//   - Each price level is a record in a second pool. A level holds its orders
//     as an intrusive FIFO in time priority. A second map finds a level by
//     (locate, side, price).
//   - Each (locate, side) keeps its levels in a sorted array with the best
//     price at the end, so the best level is one load and changes near the
//     top of the book move few entries. A new level is placed by binary
//     search and memmove. The arrays are blocks of a preallocated slot arena
//     in power-of-two size classes; a side that outgrows its block moves to
//     the next class, and its old block goes on that class's free list. A
//     side keeps its block when it empties. (A linked list placed by walking
//     from the best level was 22x slower than itchcpp on deep synthetic
//     books; docs/ITCH_BOOK.md has the numbers.)
//
// Semantics:
//   - Execution (E, C) and cancel (X) reduce an order's shares; an order whose
//     shares reach zero is removed. C's execution price does not move the
//     order: the shares came off the order at its own price.
//   - Replace (U) removes the original order and adds the new reference at the
//     back of the queue at the new price, on the original side and locate
//     (spec: the replacement loses time priority).
//   - Errors leave the book unchanged: an unknown reference, a duplicate
//     reference, a message locate that differs from the order's, a reduction
//     larger than the order's shares, a side other than 'B' or 'S', or a full
//     pool.
//
// Not thread safe: one thread applies and queries.

#pragma once

#include <lobwire/itch/itch.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>

namespace lobwire::itch {

enum class BookError : std::uint8_t {
  kOk = 0,
  kDuplicateOrder,  // add or replace names a reference already live
  kUnknownOrder,    // execute, cancel, delete or replace names no live order
  kLocateMismatch,  // message locate differs from the order's locate
  kOverfill,        // execute or cancel exceeds the order's remaining shares
  kBadSide,         // side is not 'B' or 'S'
  kOrderPoolFull,   // no free order record
  kLevelPoolFull,   // no free price level record
  kLevelSlotsFull,  // the side's level array must grow and the slot arena has no block for it
};

// Not hot path; defined in src/itch/book.cpp.
const char* to_string(BookError e) noexcept;

enum class Side : std::uint8_t { kBid = 0, kAsk = 1 };

struct BookCapacity {
  std::uint32_t max_orders = 0;  // live orders at once
  std::uint32_t max_levels = 0;  // live price levels at once, all locates and sides
  // Entries in the arena that holds every side's sorted level array. 0 means
  // 4 * max_levels + 1024. Each side in use holds a power-of-two block of at
  // least 8 entries, sized for the most levels it has ever had, and blocks
  // a side outgrew are reused only by sides growing into the same size, so
  // no fixed multiple of max_levels is a guarantee: size it from a
  // measured peak (the book benchmark prints one) and treat kLevelSlotsFull
  // like the other capacity errors.
  std::uint32_t max_level_slots = 0;
};

struct LevelView {
  Price4 price = 0;
  std::uint64_t shares = 0;  // sum of the level's orders' remaining shares
  std::uint32_t orders = 0;
  friend constexpr bool operator==(const LevelView&, const LevelView&) noexcept = default;
};

struct OrderView {
  std::uint64_t ref = 0;
  std::uint16_t locate = 0;
  Side side = Side::kBid;
  std::uint32_t shares = 0;
  Price4 price = 0;
  friend constexpr bool operator==(const OrderView&, const OrderView&) noexcept = default;
};

namespace detail {

inline constexpr std::uint32_t kNil = 0xffffffffu;

// Fixed-capacity open-addressed map from a 64-bit key to a 32-bit index.
// Capacity is a power of two at least twice the most keys it will hold, so the
// load factor stays at or below 0.5 and every probe sequence ends at an empty
// slot. The caller guarantees it never inserts more than max_keys keys (the
// book's pools are the same size). Hot path: no allocation after construction.
class IndexMap {
 public:
  explicit IndexMap(std::uint32_t max_keys)
      : capacity_(std::bit_ceil(std::size_t{2} * (max_keys < 4 ? 4 : max_keys))),
        mask_(capacity_ - 1),
        shift_(64 - std::countr_zero(capacity_)),
        slots_(new Slot[capacity_]) {
    for (std::size_t i = 0; i < capacity_; ++i) slots_[i] = Slot{0, kNil};
  }

  std::uint32_t find(std::uint64_t key) const noexcept {
    for (std::size_t i = home(key);; i = (i + 1) & mask_) {
      const Slot& s = slots_[i];
      if (s.value == kNil) return kNil;
      if (s.key == key) return s.value;
    }
  }

  // Precondition: key is absent and the map holds fewer than max_keys keys.
  void insert(std::uint64_t key, std::uint32_t value) noexcept {
    std::size_t i = home(key);
    while (slots_[i].value != kNil) i = (i + 1) & mask_;
    slots_[i] = Slot{key, value};
  }

  // Precondition: key is present. Backward-shift deletion: later entries of
  // the same probe run move back so no tombstone is left.
  void erase(std::uint64_t key) noexcept {
    std::size_t i = home(key);
    while (slots_[i].key != key || slots_[i].value == kNil) i = (i + 1) & mask_;
    for (std::size_t j = (i + 1) & mask_;; j = (j + 1) & mask_) {
      if (slots_[j].value == kNil) break;
      const std::size_t k = home(slots_[j].key);
      // Slot j may move to the hole at i only if its home is not inside the
      // cyclic range (i, j]; otherwise a lookup starting at k would miss it.
      if (((j - k) & mask_) >= ((j - i) & mask_)) {
        slots_[i] = slots_[j];
        i = j;
      }
    }
    slots_[i].value = kNil;
  }

 private:
  struct Slot {
    std::uint64_t key;
    std::uint32_t value;  // kNil marks an empty slot
  };

  // Fibonacci hashing: the top bits of key * 2^64/phi. Order references are
  // sequential with small gaps; the multiply spreads them over the table.
  std::size_t home(std::uint64_t key) const noexcept {
    return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> shift_);
  }

  std::size_t capacity_;
  std::size_t mask_;
  int shift_;
  std::unique_ptr<Slot[]> slots_;
};

inline std::uint64_t level_key(std::uint16_t locate, Side side, Price4 price) noexcept {
  return (std::uint64_t{locate} << 33) | (std::uint64_t{static_cast<std::uint8_t>(side)} << 32) | price;
}

inline bool to_side(char c, Side& out) noexcept {
  if (c == 'B') {
    out = Side::kBid;
    return true;
  }
  if (c == 'S') {
    out = Side::kAsk;
    return true;
  }
  return false;
}

}  // namespace detail

class Book {
 public:
  static constexpr std::size_t kLocates = 65536;  // stock locate is a u16

  explicit Book(BookCapacity cap)
      : cap_(cap),
        orders_(new Order[cap.max_orders == 0 ? 1 : cap.max_orders]),
        levels_(new Level[cap.max_levels == 0 ? 1 : cap.max_levels]),
        sides_(new SideArray[kLocates * 2]),
        slots_(cap.max_level_slots != 0 ? cap.max_level_slots
                                        : static_cast<std::uint32_t>(
                                              std::min<std::uint64_t>(std::uint64_t{4} * cap.max_levels + 1024,
                                                                      std::uint64_t{0xffffffffu}))),
        entries_(new Entry[slots_ == 0 ? 1 : slots_]),
        order_index_(cap.max_orders),
        level_index_(cap.max_levels) {
    cap_.max_level_slots = slots_;
    for (std::uint32_t i = 0; i < cap.max_orders; ++i) orders_[i].next = i + 1 < cap.max_orders ? i + 1 : detail::kNil;
    for (std::uint32_t i = 0; i < cap.max_levels; ++i) levels_[i].next_free = i + 1 < cap.max_levels ? i + 1 : detail::kNil;
    free_order_ = cap.max_orders > 0 ? 0 : detail::kNil;
    free_level_ = cap.max_levels > 0 ? 0 : detail::kNil;
    for (auto& f : free_blocks_) f = detail::kNil;
  }

  Book(const Book&) = delete;
  Book& operator=(const Book&) = delete;

  // --- Updates. Hot path. -------------------------------------------------

  BookError apply(const AddOrder& m) noexcept {
    return add(m.c.stock_locate, m.order_ref, m.side, m.shares, m.price);
  }
  BookError apply(const AddOrderMpid& m) noexcept {
    return add(m.c.stock_locate, m.order_ref, m.side, m.shares, m.price);
  }
  BookError apply(const OrderExecuted& m) noexcept {
    return reduce(m.c.stock_locate, m.order_ref, m.executed_shares);
  }
  BookError apply(const OrderExecutedWithPrice& m) noexcept {
    return reduce(m.c.stock_locate, m.order_ref, m.executed_shares);
  }
  BookError apply(const OrderCancel& m) noexcept {
    return reduce(m.c.stock_locate, m.order_ref, m.cancelled_shares);
  }
  BookError apply(const OrderDelete& m) noexcept { return remove(m.c.stock_locate, m.order_ref); }
  BookError apply(const OrderReplace& m) noexcept {
    return replace(m.c.stock_locate, m.original_order_ref, m.new_order_ref, m.shares, m.price);
  }
  // Every other message type leaves the book unchanged.
  template <class T>
  BookError apply(const T&) noexcept {
    return BookError::kOk;
  }

  // --- Queries. Hot path. -------------------------------------------------

  std::optional<LevelView> best(std::uint16_t locate, Side side) const noexcept {
    const SideArray& s = sides_[slot(locate, side)];
    if (s.size == 0) return std::nullopt;
    return view(levels_[entries_[s.off + s.size - 1].level]);
  }

  // Writes up to out.size() levels, best first; returns how many.
  std::size_t depth(std::uint16_t locate, Side side, std::span<LevelView> out) const noexcept {
    const SideArray& s = sides_[slot(locate, side)];
    const std::size_t n = std::min<std::size_t>(s.size, out.size());
    for (std::size_t i = 0; i < n; ++i) out[i] = view(levels_[entries_[s.off + s.size - 1 - i].level]);
    return n;
  }

  std::optional<OrderView> order(std::uint64_t ref) const noexcept {
    const std::uint32_t o = order_index_.find(ref);
    if (o == detail::kNil) return std::nullopt;
    return view(orders_[o]);
  }

  // Calls f(const LevelView&, const OrderView&) for every order of one side,
  // levels best first, orders in time priority within a level.
  template <class F>
  void for_each_order(std::uint16_t locate, Side side, F&& f) const {
    const SideArray& s = sides_[slot(locate, side)];
    for (std::uint32_t i = s.size; i-- > 0;) {
      const std::uint32_t l = entries_[s.off + i].level;
      const LevelView lv = view(levels_[l]);
      for (std::uint32_t o = levels_[l].head; o != detail::kNil; o = orders_[o].next) f(lv, view(orders_[o]));
    }
  }

  std::uint32_t live_orders() const noexcept { return live_orders_; }
  std::uint32_t live_levels() const noexcept { return live_levels_; }
  // Arena entries carved so far (a high-water mark: blocks are reused, never
  // returned). Size max_level_slots from this on a representative corpus.
  std::uint32_t used_level_slots() const noexcept { return used_slots_; }
  const BookCapacity& capacity() const noexcept { return cap_; }

 private:
  struct Order {
    std::uint64_t ref = 0;
    std::uint32_t shares = 0;
    Price4 price = 0;
    std::uint32_t level = detail::kNil;
    std::uint32_t prev = detail::kNil;  // toward the head of the level's queue
    std::uint32_t next = detail::kNil;  // toward the tail; free-list link when free
    std::uint16_t locate = 0;
    Side side = Side::kBid;
  };
  static_assert(sizeof(Order) == 32, "two orders per 64-byte line");

  struct Level {
    Price4 price = 0;
    std::uint32_t orders = 0;
    std::uint64_t shares = 0;
    std::uint32_t head = detail::kNil;       // oldest order
    std::uint32_t tail = detail::kNil;       // newest order
    std::uint32_t next_free = detail::kNil;  // free-list link when free
    std::uint16_t locate = 0;
    Side side = Side::kBid;
  };
  static_assert(sizeof(Level) == 32, "two levels per 64-byte line");

  // One entry of a side's sorted level array. key is the price for bids and
  // its complement for asks, so every array ascends and its best is last.
  struct Entry {
    std::uint32_t key;
    std::uint32_t level;  // free-list link (next block offset) in a free block's first entry
  };

  struct SideArray {
    std::uint32_t off = 0;   // first entry in entries_
    std::uint32_t size = 0;  // live levels
    std::uint8_t cls = 0;    // block holds 1 << cls entries; 0 means no block yet
  };

  static constexpr std::uint8_t kMinCls = 3;  // 8 entries
  static constexpr std::uint8_t kMaxCls = 32;

  static std::size_t slot(std::uint16_t locate, Side side) noexcept {
    return std::size_t{locate} * 2 + static_cast<std::uint8_t>(side);
  }
  static std::uint32_t entry_key(Side side, Price4 price) noexcept { return side == Side::kBid ? price : ~price; }
  static std::uint64_t block_size(std::uint8_t cls) noexcept { return cls == 0 ? 0 : std::uint64_t{1} << cls; }

  static LevelView view(const Level& l) noexcept { return LevelView{l.price, l.shares, l.orders}; }
  static OrderView view(const Order& o) noexcept { return OrderView{o.ref, o.locate, o.side, o.shares, o.price}; }

  BookError add(std::uint16_t locate, std::uint64_t ref, char side_char, std::uint32_t shares, Price4 price) noexcept {
    Side side;
    if (!detail::to_side(side_char, side)) return BookError::kBadSide;
    if (order_index_.find(ref) != detail::kNil) return BookError::kDuplicateOrder;
    if (free_order_ == detail::kNil) return BookError::kOrderPoolFull;
    const std::uint64_t lk = detail::level_key(locate, side, price);
    std::uint32_t l = level_index_.find(lk);
    if (l == detail::kNil) {
      if (free_level_ == detail::kNil) return BookError::kLevelPoolFull;
      if (!reserve_entry(sides_[slot(locate, side)])) return BookError::kLevelSlotsFull;
      l = new_level(lk, locate, side, price);
    }
    insert_order(l, ref, shares);
    return BookError::kOk;
  }

  BookError reduce(std::uint16_t locate, std::uint64_t ref, std::uint32_t n) noexcept {
    const std::uint32_t o = order_index_.find(ref);
    if (o == detail::kNil) return BookError::kUnknownOrder;
    Order& ord = orders_[o];
    if (ord.locate != locate) return BookError::kLocateMismatch;
    if (n > ord.shares) return BookError::kOverfill;
    ord.shares -= n;
    levels_[ord.level].shares -= n;
    if (ord.shares == 0) erase_order(o);
    return BookError::kOk;
  }

  BookError remove(std::uint16_t locate, std::uint64_t ref) noexcept {
    const std::uint32_t o = order_index_.find(ref);
    if (o == detail::kNil) return BookError::kUnknownOrder;
    if (orders_[o].locate != locate) return BookError::kLocateMismatch;
    levels_[orders_[o].level].shares -= orders_[o].shares;
    erase_order(o);
    return BookError::kOk;
  }

  BookError replace(std::uint16_t locate, std::uint64_t old_ref, std::uint64_t new_ref, std::uint32_t shares,
                    Price4 price) noexcept {
    const std::uint32_t o = order_index_.find(old_ref);
    if (o == detail::kNil) return BookError::kUnknownOrder;
    const Order old = orders_[o];
    if (old.locate != locate) return BookError::kLocateMismatch;
    if (order_index_.find(new_ref) != detail::kNil) return BookError::kDuplicateOrder;  // includes new == old
    // Check level capacity before changing anything. Removing the old order
    // frees its level if it was the level's only order; the new price needs a
    // level only if none exists there yet.
    const std::uint64_t lk = detail::level_key(locate, old.side, price);
    const bool frees_level = levels_[old.level].orders == 1;
    const bool needs_level = level_index_.find(lk) == detail::kNil;
    // Replace keeps the side, so a freed level also frees an entry in the
    // array the new level goes into.
    if (needs_level && !frees_level) {
      if (free_level_ == detail::kNil) return BookError::kLevelPoolFull;
      if (!reserve_entry(sides_[slot(locate, old.side)])) return BookError::kLevelSlotsFull;
    }
    levels_[old.level].shares -= old.shares;
    erase_order(o);  // frees an order record, so the add below cannot fail
    std::uint32_t l = level_index_.find(lk);
    if (l == detail::kNil) l = new_level(lk, locate, old.side, price);
    insert_order(l, new_ref, shares);
    return BookError::kOk;
  }

  // Makes room for one more entry in a side's array, moving the array to a
  // block of the next size class if it is full. Returns false, changing
  // nothing, if no block is free and the arena is used up. Not on the common
  // path: a side grows a class only when it passes a new power of two.
  bool reserve_entry(SideArray& s) noexcept {
    if (s.size < block_size(s.cls)) return true;
    const std::uint8_t cls = s.cls == 0 ? kMinCls : static_cast<std::uint8_t>(s.cls + 1);
    if (cls >= kMaxCls) return false;
    std::uint32_t off = free_blocks_[cls];
    if (off != detail::kNil) {
      free_blocks_[cls] = entries_[off].level;
    } else {
      if (block_size(cls) > slots_ - used_slots_) return false;
      off = used_slots_;
      used_slots_ += static_cast<std::uint32_t>(block_size(cls));
    }
    if (s.size > 0) std::memcpy(&entries_[off], &entries_[s.off], std::size_t{s.size} * sizeof(Entry));
    if (s.cls != 0) {
      entries_[s.off].level = free_blocks_[s.cls];
      free_blocks_[s.cls] = s.off;
    }
    s.off = off;
    s.cls = cls;
    return true;
  }

  // Takes a free level and inserts it in its side's array in price order.
  // Precondition: reserve_entry succeeded for this side.
  std::uint32_t new_level(std::uint64_t key, std::uint16_t locate, Side side, Price4 price) noexcept {
    const std::uint32_t l = free_level_;
    free_level_ = levels_[l].next_free;
    Level& lv = levels_[l];
    lv = Level{};
    lv.price = price;
    lv.locate = locate;
    lv.side = side;
    SideArray& s = sides_[slot(locate, side)];
    Entry* a = &entries_[s.off];
    const std::uint32_t k = entry_key(side, price);
    // A new best level is the common case on a live feed; skip the search.
    std::uint32_t pos = s.size;
    if (s.size > 0 && k < a[s.size - 1].key) {
      pos = static_cast<std::uint32_t>(std::lower_bound(a, a + s.size, k, [](const Entry& e, std::uint32_t v) {
                                         return e.key < v;
                                       }) -
                                       a);
      std::memmove(a + pos + 1, a + pos, std::size_t{s.size - pos} * sizeof(Entry));
    }
    a[pos] = Entry{k, l};
    ++s.size;
    level_index_.insert(key, l);
    ++live_levels_;
    return l;
  }

  void free_level(std::uint32_t l) noexcept {
    Level& lv = levels_[l];
    SideArray& s = sides_[slot(lv.locate, lv.side)];
    Entry* a = &entries_[s.off];
    const std::uint32_t k = entry_key(lv.side, lv.price);
    if (a[s.size - 1].key != k) {
      const std::uint32_t pos = static_cast<std::uint32_t>(
          std::lower_bound(a, a + s.size, k, [](const Entry& e, std::uint32_t v) { return e.key < v; }) - a);
      std::memmove(a + pos, a + pos + 1, std::size_t{s.size - pos - 1} * sizeof(Entry));
    }
    --s.size;
    level_index_.erase(detail::level_key(lv.locate, lv.side, lv.price));
    lv.next_free = free_level_;
    free_level_ = l;
    --live_levels_;
  }

  // Precondition: a free order record exists and ref is absent.
  void insert_order(std::uint32_t l, std::uint64_t ref, std::uint32_t shares) noexcept {
    const std::uint32_t o = free_order_;
    free_order_ = orders_[o].next;
    Level& lv = levels_[l];
    Order& ord = orders_[o];
    ord.ref = ref;
    ord.shares = shares;
    ord.price = lv.price;
    ord.level = l;
    ord.locate = lv.locate;
    ord.side = lv.side;
    ord.prev = lv.tail;
    ord.next = detail::kNil;
    if (lv.tail == detail::kNil) {
      lv.head = o;
    } else {
      orders_[lv.tail].next = o;
    }
    lv.tail = o;
    ++lv.orders;
    lv.shares += shares;
    order_index_.insert(ref, o);
    ++live_orders_;
  }

  // Unlinks an order whose shares are already taken off its level's total,
  // and frees its level if it was the last order there.
  void erase_order(std::uint32_t o) noexcept {
    Order& ord = orders_[o];
    Level& lv = levels_[ord.level];
    if (ord.prev == detail::kNil) {
      lv.head = ord.next;
    } else {
      orders_[ord.prev].next = ord.next;
    }
    if (ord.next == detail::kNil) {
      lv.tail = ord.prev;
    } else {
      orders_[ord.next].prev = ord.prev;
    }
    --lv.orders;
    const std::uint32_t l = ord.level;
    order_index_.erase(ord.ref);
    ord.next = free_order_;
    free_order_ = o;
    --live_orders_;
    if (levels_[l].orders == 0) free_level(l);
  }

  BookCapacity cap_;
  std::unique_ptr<Order[]> orders_;
  std::unique_ptr<Level[]> levels_;
  std::unique_ptr<SideArray[]> sides_;  // [locate * 2 + side]
  std::uint32_t slots_;                 // arena size in entries
  std::uint32_t used_slots_ = 0;        // bump pointer into the arena
  std::unique_ptr<Entry[]> entries_;
  std::uint32_t free_blocks_[kMaxCls];  // per size class: first free block's offset or kNil
  detail::IndexMap order_index_;
  detail::IndexMap level_index_;
  std::uint32_t free_order_ = detail::kNil;
  std::uint32_t free_level_ = detail::kNil;
  std::uint32_t live_orders_ = 0;
  std::uint32_t live_levels_ = 0;
};

}  // namespace lobwire::itch
