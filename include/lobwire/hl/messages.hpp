// Typed Hyperliquid websocket market data messages and the specialized
// parser entry point.
//
// Shapes are from the "Subscriptions" page of the Hyperliquid docs (verified
// 2026-12-13): l2Book carries WsBook, trades carries WsTrade[], bbo carries
// WsBbo. Every message is an envelope {"channel": <name>, "data": <payload>}.
//
// Prices and sizes are exact integers in the coin's scale (see decimal.hpp);
// timestamps are the exchange's milliseconds since the epoch, as sent.
//
// Hot path: parse_message does no allocation, throws nothing, and takes no
// locks. All output storage is owned by the caller and reused across calls.

#pragma once

#include <lobwire/hl/decimal.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace lobwire::hl {

inline constexpr std::size_t kMaxCoinLen = 32;
inline constexpr std::size_t kMaxCoins = 64;
// l2Book sends at most 20 levels per side (observed in the official
// order_book_server examples; to verify against recordings). A message with
// more is rejected as kTooManyLevels rather than truncated.
inline constexpr std::size_t kMaxBookLevels = 20;

using CoinId = std::uint16_t;

// Fixed-capacity coin name to (id, scale) table, filled at startup from the
// info endpoint's meta response. Lookup is a linear scan; a feed handler
// subscribes to a handful of coins, so a hash table would not pay for itself
// (unmeasured; revisit only with a profile that says otherwise).
class CoinTable {
 public:
  // Returns false if the table is full, the name is empty or longer than
  // kMaxCoinLen, or the name is already present. Not hot path.
  bool add(std::string_view coin, Scale scale) noexcept {
    if (size_ == kMaxCoins || coin.empty() || coin.size() > kMaxCoinLen || find(coin) >= 0) {
      return false;
    }
    Entry& e = entries_[size_++];
    std::memcpy(e.name.data(), coin.data(), coin.size());
    e.len = static_cast<std::uint8_t>(coin.size());
    e.scale = scale;
    return true;
  }

  // Returns the coin's id, or -1 if unknown.
  int find(std::string_view coin) const noexcept {
    for (std::size_t i = 0; i < size_; ++i) {
      const Entry& e = entries_[i];
      if (e.len == coin.size() && std::memcmp(e.name.data(), coin.data(), coin.size()) == 0) {
        return static_cast<int>(i);
      }
    }
    return -1;
  }

  Scale scale(CoinId id) const noexcept { return entries_[id].scale; }
  std::string_view name(CoinId id) const noexcept {
    return {entries_[id].name.data(), entries_[id].len};
  }
  std::size_t size() const noexcept { return size_; }

 private:
  struct Entry {
    std::array<char, kMaxCoinLen> name{};
    std::uint8_t len = 0;
    Scale scale{};
  };
  std::array<Entry, kMaxCoins> entries_{};
  std::size_t size_ = 0;
};

struct Level {
  std::int64_t px = 0;   // units of 10^-px_decimals
  std::uint64_t sz = 0;  // units of 10^-sz_decimals
  std::uint32_t n = 0;   // number of orders at the level

  friend constexpr bool operator==(const Level&, const Level&) noexcept = default;
};

// WsBook: levels[0] is bids, levels[1] is asks, in the order sent.
struct L2Book {
  CoinId coin = 0;
  std::uint64_t time = 0;
  std::uint8_t n_bids = 0;
  std::uint8_t n_asks = 0;
  std::array<Level, kMaxBookLevels> bids{};
  std::array<Level, kMaxBookLevels> asks{};
};

// Compares only the levels in use; slots past n_bids and n_asks hold stale
// data from earlier messages by design (clearing them would cost a write per
// slot per message for nothing).
constexpr bool operator==(const L2Book& a, const L2Book& b) noexcept {
  if (a.coin != b.coin || a.time != b.time || a.n_bids != b.n_bids || a.n_asks != b.n_asks) {
    return false;
  }
  for (std::size_t i = 0; i < a.n_bids; ++i) {
    if (!(a.bids[i] == b.bids[i])) return false;
  }
  for (std::size_t i = 0; i < a.n_asks; ++i) {
    if (!(a.asks[i] == b.asks[i])) return false;
  }
  return true;
}

// WsBbo: either side may be null.
struct Bbo {
  CoinId coin = 0;
  std::uint64_t time = 0;
  bool has_bid = false;
  bool has_ask = false;
  Level bid{};
  Level ask{};
};

constexpr bool operator==(const Bbo& a, const Bbo& b) noexcept {
  return a.coin == b.coin && a.time == b.time && a.has_bid == b.has_bid &&
         a.has_ask == b.has_ask && (!a.has_bid || a.bid == b.bid) &&
         (!a.has_ask || a.ask == b.ask);
}

// WsTrade.side: "B" or "A", the aggressor side as sent by the exchange.
enum class Side : std::uint8_t { kBid = 0, kAsk = 1 };

struct Trade {
  CoinId coin = 0;
  Side side = Side::kBid;
  std::int64_t px = 0;
  std::uint64_t sz = 0;
  std::uint64_t time = 0;
  std::uint64_t tid = 0;
  std::array<std::uint8_t, 32> hash{};    // "0x" + 64 hex digits
  std::array<std::uint8_t, 20> buyer{};   // users[0]
  std::array<std::uint8_t, 20> seller{};  // users[1]

  friend constexpr bool operator==(const Trade&, const Trade&) noexcept = default;
};

enum class Channel : std::uint8_t { kNone = 0, kL2Book, kTrades, kBbo };

enum class ParseError : std::uint8_t {
  kOk = 0,
  kSyntax,              // not valid JSON where the parser looked
  kShape,               // valid JSON, but not the expected shape: unknown,
                        // missing, or duplicate key; wrong value type; string
                        // escape where none is expected; non-integer number
  kUnsupportedChannel,  // well-formed envelope for a channel lobwire does not
                        // parse (subscriptionResponse, pong, ...); not an error
                        // in the feed, the caller skips it
  kUnknownCoin,         // coin not in the CoinTable
  kPrecision,           // more decimals than the coin's scale allows
  kOverflow,            // number does not fit its field
  kTooManyLevels,       // more than kMaxBookLevels on one side
  kTooManyTrades,       // more trades than the caller's buffer holds
};

const char* to_string(ParseError e) noexcept;

struct ParseResult {
  ParseError error = ParseError::kOk;
  std::uint32_t offset = 0;  // byte offset at which the error was detected

  constexpr bool ok() const noexcept { return error == ParseError::kOk; }
};

// Caller-owned output, reused across calls. Only the member selected by
// channel is valid after a successful parse; on error, the contents are
// unspecified and must not be used.
struct Message {
  Channel channel = Channel::kNone;
  L2Book book{};
  Bbo bbo{};
  std::span<Trade> trade_buf{};  // capacity for a trades message
  std::size_t trade_count = 0;   // trades written to trade_buf

  std::span<const Trade> trades() const noexcept { return trade_buf.first(trade_count); }
};

// Parses one websocket text frame.
//
// Contract:
//   - The envelope's first key must be "channel". Inside data, keys may come
//     in any order, but each required key must appear exactly once and no
//     other key may appear. The exchange has changed field order between its
//     public API and its open-source server, so order is not assumed; unknown
//     keys are rejected because a new field may mean a changed meaning.
//   - JSON whitespace between tokens is accepted. String escapes are rejected
//     (kShape): no field in these messages needs one.
//   - Input is read only within [json.data(), json.data() + json.size()); no
//     padding is required.
//
// Hot path.
ParseResult parse_message(std::string_view json, const CoinTable& coins, Message& out) noexcept;

}  // namespace lobwire::hl
