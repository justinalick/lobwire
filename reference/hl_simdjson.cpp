// See hl_simdjson.hpp.

#include "hl_simdjson.hpp"

#include <cstdint>
#include <limits>
#include <string_view>
#include <utility>

namespace lobwire::hl::reference {

namespace {

using simdjson::error_code;
namespace od = simdjson::ondemand;

constexpr std::uint64_t kMaxPx = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());

ParseError map(error_code e) noexcept {
  switch (e) {
    case simdjson::SUCCESS: return ParseError::kOk;
    case simdjson::INCORRECT_TYPE: return ParseError::kShape;
    case simdjson::NUMBER_OUT_OF_RANGE:
    case simdjson::BIGINT_ERROR: return ParseError::kOverflow;
    default: return ParseError::kSyntax;
  }
}

#define LW_TRY(expr)                    \
  do {                                  \
    if (auto lw_e_ = (expr); lw_e_) {   \
      return map(lw_e_);                \
    }                                   \
  } while (false)

#define LW_CHECK(expr)                            \
  do {                                            \
    if (auto lw_e_ = (expr); lw_e_ != ParseError::kOk) { \
      return lw_e_;                               \
    }                                             \
  } while (false)

ParseError from_decimal(DecimalError e) noexcept {
  switch (e) {
    case DecimalError::kOk: return ParseError::kOk;
    case DecimalError::kSyntax: return ParseError::kShape;
    case DecimalError::kPrecision: return ParseError::kPrecision;
    case DecimalError::kOverflow: return ParseError::kOverflow;
  }
  return ParseError::kShape;
}

struct RawLevel {
  std::string_view px, sz;
  std::uint32_t n = 0;
};

ParseError convert(const RawLevel& raw, Scale scale, Level& out) noexcept {
  std::uint64_t px = 0;
  std::uint64_t sz = 0;
  LW_CHECK(from_decimal(parse_decimal(raw.px, scale.px_decimals, kMaxPx, px)));
  LW_CHECK(from_decimal(parse_decimal(raw.sz, scale.sz_decimals, UINT64_MAX, sz)));
  out.px = static_cast<std::int64_t>(px);
  out.sz = sz;
  out.n = raw.n;
  return ParseError::kOk;
}

int nibble(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

template <std::size_t N>
ParseError hex(od::value v, std::array<std::uint8_t, N>& out) noexcept {
  std::string_view s;
  LW_TRY(v.get_string().get(s));
  if (s.size() != 2 + 2 * N || s[0] != '0' || s[1] != 'x') return ParseError::kShape;
  for (std::size_t i = 0; i < N; ++i) {
    const int hi = nibble(s[2 + 2 * i]);
    const int lo = nibble(s[3 + 2 * i]);
    if ((hi | lo) < 0) return ParseError::kShape;
    out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
  }
  return ParseError::kOk;
}

ParseError coin(od::value v, const CoinTable& coins, CoinId& out) noexcept {
  std::string_view s;
  LW_TRY(v.get_string().get(s));
  const int id = coins.find(s);
  if (id < 0) return ParseError::kUnknownCoin;
  out = static_cast<CoinId>(id);
  return ParseError::kOk;
}

ParseError level(od::value v, RawLevel& out) noexcept {
  od::object obj;
  LW_TRY(v.get_object().get(obj));
  unsigned seen = 0;
  for (auto f : obj) {
    od::field field;
    LW_TRY(std::move(f).get(field));
    std::string_view k;
    LW_TRY(field.unescaped_key().get(k));
    od::value val = field.value();
    unsigned bit = 0;
    if (k == "px") {
      bit = 1;
      if (seen & bit) return ParseError::kShape;
      LW_TRY(val.get_string().get(out.px));
    } else if (k == "sz") {
      bit = 2;
      if (seen & bit) return ParseError::kShape;
      LW_TRY(val.get_string().get(out.sz));
    } else if (k == "n") {
      bit = 4;
      if (seen & bit) return ParseError::kShape;
      std::uint64_t n = 0;
      LW_TRY(val.get_uint64().get(n));
      if (n > UINT32_MAX) return ParseError::kOverflow;
      out.n = static_cast<std::uint32_t>(n);
    } else {
      return ParseError::kShape;
    }
    seen |= bit;
  }
  return seen == 7 ? ParseError::kOk : ParseError::kShape;
}

ParseError level_array(od::value v, std::array<RawLevel, kMaxBookLevels>& out, std::uint8_t& count) noexcept {
  od::array arr;
  LW_TRY(v.get_array().get(arr));
  count = 0;
  for (auto e : arr) {
    od::value lv;
    LW_TRY(std::move(e).get(lv));
    if (count == kMaxBookLevels) return ParseError::kTooManyLevels;
    LW_CHECK(level(lv, out[count]));
    ++count;
  }
  return ParseError::kOk;
}

ParseError l2book(od::value v, const CoinTable& coins, L2Book& out) noexcept {
  std::array<RawLevel, kMaxBookLevels> bids;
  std::array<RawLevel, kMaxBookLevels> asks;
  std::uint8_t n_bids = 0;
  std::uint8_t n_asks = 0;
  od::object obj;
  LW_TRY(v.get_object().get(obj));
  unsigned seen = 0;
  for (auto f : obj) {
    od::field field;
    LW_TRY(std::move(f).get(field));
    std::string_view k;
    LW_TRY(field.unescaped_key().get(k));
    od::value val = field.value();
    unsigned bit = 0;
    if (k == "coin") {
      bit = 1;
      if (seen & bit) return ParseError::kShape;
      LW_CHECK(coin(val, coins, out.coin));
    } else if (k == "levels") {
      bit = 2;
      if (seen & bit) return ParseError::kShape;
      od::array sides;
      LW_TRY(val.get_array().get(sides));
      int i = 0;
      for (auto s : sides) {
        od::value side;
        LW_TRY(std::move(s).get(side));
        if (i == 0) {
          LW_CHECK(level_array(side, bids, n_bids));
        } else if (i == 1) {
          LW_CHECK(level_array(side, asks, n_asks));
        } else {
          return ParseError::kShape;
        }
        ++i;
      }
      if (i != 2) return ParseError::kShape;
    } else if (k == "time") {
      bit = 4;
      if (seen & bit) return ParseError::kShape;
      LW_TRY(val.get_uint64().get(out.time));
    } else {
      return ParseError::kShape;
    }
    seen |= bit;
  }
  if (seen != 7) return ParseError::kShape;
  const Scale scale = coins.scale(out.coin);
  for (std::uint8_t i = 0; i < n_bids; ++i) LW_CHECK(convert(bids[i], scale, out.bids[i]));
  for (std::uint8_t i = 0; i < n_asks; ++i) LW_CHECK(convert(asks[i], scale, out.asks[i]));
  out.n_bids = n_bids;
  out.n_asks = n_asks;
  return ParseError::kOk;
}

ParseError bbo(od::value v, const CoinTable& coins, Bbo& out) noexcept {
  RawLevel raw[2];
  bool has[2] = {false, false};
  od::object obj;
  LW_TRY(v.get_object().get(obj));
  unsigned seen = 0;
  for (auto f : obj) {
    od::field field;
    LW_TRY(std::move(f).get(field));
    std::string_view k;
    LW_TRY(field.unescaped_key().get(k));
    od::value val = field.value();
    unsigned bit = 0;
    if (k == "coin") {
      bit = 1;
      if (seen & bit) return ParseError::kShape;
      LW_CHECK(coin(val, coins, out.coin));
    } else if (k == "time") {
      bit = 2;
      if (seen & bit) return ParseError::kShape;
      LW_TRY(val.get_uint64().get(out.time));
    } else if (k == "bbo") {
      bit = 4;
      if (seen & bit) return ParseError::kShape;
      od::array arr;
      LW_TRY(val.get_array().get(arr));
      int i = 0;
      for (auto e : arr) {
        od::value side;
        LW_TRY(std::move(e).get(side));
        if (i > 1) return ParseError::kShape;
        bool is_null = false;
        LW_TRY(side.is_null().get(is_null));
        has[i] = !is_null;
        if (!is_null) LW_CHECK(level(side, raw[i]));
        ++i;
      }
      if (i != 2) return ParseError::kShape;
    } else {
      return ParseError::kShape;
    }
    seen |= bit;
  }
  if (seen != 7) return ParseError::kShape;
  const Scale scale = coins.scale(out.coin);
  if (has[0]) LW_CHECK(convert(raw[0], scale, out.bid));
  if (has[1]) LW_CHECK(convert(raw[1], scale, out.ask));
  out.has_bid = has[0];
  out.has_ask = has[1];
  return ParseError::kOk;
}

ParseError trade(od::value v, const CoinTable& coins, Trade& out) noexcept {
  RawLevel raw;
  od::object obj;
  LW_TRY(v.get_object().get(obj));
  unsigned seen = 0;
  for (auto f : obj) {
    od::field field;
    LW_TRY(std::move(f).get(field));
    std::string_view k;
    LW_TRY(field.unescaped_key().get(k));
    od::value val = field.value();
    unsigned bit = 0;
    if (k == "coin") {
      bit = 1;
      if (seen & bit) return ParseError::kShape;
      LW_CHECK(coin(val, coins, out.coin));
    } else if (k == "side") {
      bit = 2;
      if (seen & bit) return ParseError::kShape;
      std::string_view s;
      LW_TRY(val.get_string().get(s));
      if (s == "B") {
        out.side = Side::kBid;
      } else if (s == "A") {
        out.side = Side::kAsk;
      } else {
        return ParseError::kShape;
      }
    } else if (k == "px") {
      bit = 4;
      if (seen & bit) return ParseError::kShape;
      LW_TRY(val.get_string().get(raw.px));
    } else if (k == "sz") {
      bit = 8;
      if (seen & bit) return ParseError::kShape;
      LW_TRY(val.get_string().get(raw.sz));
    } else if (k == "hash") {
      bit = 16;
      if (seen & bit) return ParseError::kShape;
      LW_CHECK(hex(val, out.hash));
    } else if (k == "time") {
      bit = 32;
      if (seen & bit) return ParseError::kShape;
      LW_TRY(val.get_uint64().get(out.time));
    } else if (k == "tid") {
      bit = 64;
      if (seen & bit) return ParseError::kShape;
      LW_TRY(val.get_uint64().get(out.tid));
    } else if (k == "users") {
      bit = 128;
      if (seen & bit) return ParseError::kShape;
      od::array arr;
      LW_TRY(val.get_array().get(arr));
      int i = 0;
      for (auto e : arr) {
        od::value u;
        LW_TRY(std::move(e).get(u));
        if (i == 0) {
          LW_CHECK(hex(u, out.buyer));
        } else if (i == 1) {
          LW_CHECK(hex(u, out.seller));
        } else {
          return ParseError::kShape;
        }
        ++i;
      }
      if (i != 2) return ParseError::kShape;
    } else {
      return ParseError::kShape;
    }
    seen |= bit;
  }
  if (seen != 255) return ParseError::kShape;
  Level lv;
  LW_CHECK(convert(raw, coins.scale(out.coin), lv));
  out.px = lv.px;
  out.sz = lv.sz;
  return ParseError::kOk;
}

ParseError trades(od::value v, const CoinTable& coins, Message& out) noexcept {
  out.trade_count = 0;
  od::array arr;
  LW_TRY(v.get_array().get(arr));
  for (auto e : arr) {
    od::value t;
    LW_TRY(std::move(e).get(t));
    if (out.trade_count == out.trade_buf.size()) return ParseError::kTooManyTrades;
    LW_CHECK(trade(t, coins, out.trade_buf[out.trade_count]));
    ++out.trade_count;
  }
  return ParseError::kOk;
}

}  // namespace

SimdjsonParser::SimdjsonParser(std::size_t max_bytes) {
  // Not hot path: sizes the parser's internal buffers once.
  // A failure here leaves the parser to allocate on first use instead.
  if (parser_.allocate(max_bytes) != simdjson::SUCCESS) return;
}

ParseError SimdjsonParser::parse(simdjson::padded_string_view json, const CoinTable& coins,
                                 Message& out) noexcept {
  out.channel = Channel::kNone;
  od::document doc;
  LW_TRY(parser_.iterate(json).get(doc));
  od::object obj;
  LW_TRY(doc.get_object().get(obj));
  int i = 0;
  Channel ch = Channel::kNone;
  for (auto f : obj) {
    od::field field;
    LW_TRY(std::move(f).get(field));
    std::string_view k;
    LW_TRY(field.unescaped_key().get(k));
    od::value val = field.value();
    if (i == 0) {
      if (k != "channel") return ParseError::kShape;
      std::string_view name;
      LW_TRY(val.get_string().get(name));
      if (name == "l2Book") {
        ch = Channel::kL2Book;
      } else if (name == "trades") {
        ch = Channel::kTrades;
      } else if (name == "bbo") {
        ch = Channel::kBbo;
      } else {
        return ParseError::kUnsupportedChannel;
      }
    } else if (i == 1) {
      if (k != "data") return ParseError::kShape;
      switch (ch) {
        case Channel::kL2Book: LW_CHECK(l2book(val, coins, out.book)); break;
        case Channel::kTrades: LW_CHECK(trades(val, coins, out)); break;
        case Channel::kBbo: LW_CHECK(bbo(val, coins, out.bbo)); break;
        case Channel::kNone: return ParseError::kShape;
      }
    } else {
      return ParseError::kShape;
    }
    ++i;
  }
  if (i != 2) return ParseError::kShape;
  if (!doc.at_end()) return ParseError::kSyntax;
  out.channel = ch;
  return ParseError::kOk;
}

}  // namespace lobwire::hl::reference
