// Specialized parser for Hyperliquid l2Book, trades, and bbo messages.
//
// A single forward pass over the input with no tokenizer, no DOM, and no
// allocation. Each object is parsed by a function that knows its keys: a key
// is read as a raw string, matched against the expected names, and its value
// is parsed by the matching typed routine. A bitmask records which keys were
// seen, so missing, duplicate, and unknown keys are all rejected.
//
// Prices and sizes inside an object are kept as string views until the
// object closes, because the coin (and so the scale) may appear after them.
//
// Hot path: everything in this file. No allocation, no exceptions, no locks.

#include <lobwire/hl/hex.hpp>
#include <lobwire/hl/messages.hpp>

#include <array>
#include <cstdint>
#include <limits>

namespace lobwire::hl {

const char* to_string(ParseError e) noexcept {
  switch (e) {
    case ParseError::kOk: return "ok";
    case ParseError::kSyntax: return "syntax";
    case ParseError::kShape: return "shape";
    case ParseError::kUnsupportedChannel: return "unsupported channel";
    case ParseError::kUnknownCoin: return "unknown coin";
    case ParseError::kPrecision: return "precision";
    case ParseError::kOverflow: return "overflow";
    case ParseError::kTooManyLevels: return "too many levels";
    case ParseError::kTooManyTrades: return "too many trades";
  }
  return "?";
}

namespace {

constexpr std::uint64_t kMaxPx = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());

// Bytes that end the plain run of a JSON string: the closing quote, a
// backslash, and control bytes (< 0x20), which JSON forbids unescaped.
constexpr std::array<bool, 256> kStringStop = [] {
  std::array<bool, 256> t{};
  for (int c = 0; c < 0x20; ++c) t[static_cast<std::size_t>(c)] = true;
  t['"'] = true;
  t['\\'] = true;
  return t;
}();

class Cursor {
 public:
  explicit Cursor(std::string_view s) noexcept : begin_(s.data()), p_(s.data()), end_(s.data() + s.size()) {}

  // Records the first error only; later failures while unwinding keep it.
  bool fail(ParseError e) noexcept {
    if (err_ == ParseError::kOk) {
      err_ = e;
      err_at_ = p_;
    }
    return false;
  }
  ParseResult result() const noexcept {
    return {err_, static_cast<std::uint32_t>((err_ == ParseError::kOk ? p_ : err_at_) - begin_)};
  }

  // Whitespace never appears in compact frames, so the common case is one
  // compare: every JSON whitespace byte is <= ' ', and every byte that can
  // start a token is > ' '.
  void ws() noexcept {
    if (p_ != end_ && static_cast<unsigned char>(*p_) > ' ') return;
    while (p_ != end_ && (*p_ == ' ' || *p_ == '\n' || *p_ == '\r' || *p_ == '\t')) ++p_;
  }
  // Next non-whitespace byte, or 0 at end of input.
  char peek() noexcept {
    ws();
    return p_ != end_ ? *p_ : '\0';
  }
  bool at_end() noexcept {
    ws();
    return p_ == end_;
  }
  bool expect(char c) noexcept {
    ws();
    if (p_ != end_ && *p_ == c) {
      ++p_;
      return true;
    }
    return fail(ParseError::kSyntax);
  }
  // Consumes c if it is next.
  bool accept(char c) noexcept {
    ws();
    if (p_ != end_ && *p_ == c) {
      ++p_;
      return true;
    }
    return false;
  }

  // A JSON string without escapes. Control characters are a syntax error;
  // a backslash is valid JSON but not an expected shape.
  bool string(std::string_view& out) noexcept {
    ws();
    if (p_ == end_ || *p_ != '"') return type_mismatch();
    ++p_;
    const char* const start = p_;
    // One table load per byte instead of three compares.
    while (p_ != end_ && !kStringStop[static_cast<unsigned char>(*p_)]) ++p_;
    if (p_ == end_) return fail(ParseError::kSyntax);
    if (*p_ == '\\') return fail(ParseError::kShape);
    if (*p_ != '"') return fail(ParseError::kSyntax);  // control byte
    out = std::string_view(start, static_cast<std::size_t>(p_ - start));
    ++p_;
    return true;
  }

  // A JSON number that must be an unsigned integer no larger than max.
  bool uint(std::uint64_t max, std::uint64_t& out) noexcept {
    ws();
    if (p_ == end_) return fail(ParseError::kSyntax);
    if (*p_ == '-') return fail(ParseError::kShape);
    if (static_cast<unsigned char>(*p_ - '0') > 9) return type_mismatch();
    std::uint64_t v = 0;
    if (*p_ == '0') {
      ++p_;
      if (p_ != end_ && static_cast<unsigned char>(*p_ - '0') <= 9) return fail(ParseError::kSyntax);
    } else {
      constexpr std::uint64_t kLimit = UINT64_MAX / 10;
      while (p_ != end_ && static_cast<unsigned char>(*p_ - '0') <= 9) {
        const auto d = static_cast<std::uint64_t>(*p_ - '0');
        if (v > kLimit || (v == kLimit && d > UINT64_MAX % 10)) return fail(ParseError::kOverflow);
        v = v * 10 + d;
        ++p_;
      }
    }
    if (p_ != end_ && (*p_ == '.' || *p_ == 'e' || *p_ == 'E')) return fail(ParseError::kShape);
    if (v > max) return fail(ParseError::kOverflow);
    out = v;
    return true;
  }

  // A string holding "0x" and exactly 2 * N hex digits, decoded in the same
  // pass that finds its end: the length is fixed, so there is no separate
  // scan for the closing quote. A quote, backslash, or control byte inside
  // the digits is not a hex digit and is rejected as kShape, as any other
  // malformed hash is.
  template <std::size_t N>
  bool hex(std::array<std::uint8_t, N>& out) noexcept {
    ws();
    if (p_ == end_ || *p_ != '"') return type_mismatch();
    constexpr std::size_t kLen = 2 + 2 * N;  // "0x" + digits
    if (static_cast<std::size_t>(end_ - p_) < kLen + 2 || p_[1] != '0' || p_[2] != 'x' ||
        !decode_hex(p_ + 3, out) || p_[kLen + 1] != '"') {
      // Fall back to the generic string rules for the right error code.
      std::string_view s;
      if (!string(s)) return false;
      return fail(ParseError::kShape);
    }
    p_ += kLen + 2;
    return true;
  }

  // Key, then ':'.
  bool key(std::string_view& out) noexcept {
    ws();
    if (p_ == end_ || *p_ != '"') return fail(ParseError::kSyntax);
    return string(out) && expect(':');
  }

  // After a member: ',' means another member follows (returns true and sets
  // more); '}' ends the object.
  bool member_end(bool& more) noexcept {
    ws();
    if (p_ != end_ && *p_ == ',') {
      ++p_;
      more = true;
      return true;
    }
    if (p_ != end_ && *p_ == '}') {
      ++p_;
      more = false;
      return true;
    }
    return fail(ParseError::kSyntax);
  }

  // Same for array elements, closed by ']'.
  bool element_end(bool& more) noexcept {
    ws();
    if (p_ != end_ && *p_ == ',') {
      ++p_;
      more = true;
      return true;
    }
    if (p_ != end_ && *p_ == ']') {
      ++p_;
      more = false;
      return true;
    }
    return fail(ParseError::kSyntax);
  }

  bool null_literal() noexcept {
    ws();
    if (end_ - p_ >= 4 && p_[0] == 'n' && p_[1] == 'u' && p_[2] == 'l' && p_[3] == 'l') {
      p_ += 4;
      return true;
    }
    return fail(ParseError::kSyntax);
  }

  // Marks the error position at the current byte (for errors found after a
  // value was consumed, such as a precision error in a deferred price).
  bool fail_at(const char* where, ParseError e) noexcept {
    if (err_ == ParseError::kOk) {
      err_ = e;
      err_at_ = where;
    }
    return false;
  }

  const char* pos() const noexcept { return p_; }

 private:
  // The next byte starts some JSON value, but not the type we wanted.
  bool type_mismatch() noexcept {
    if (p_ == end_) return fail(ParseError::kSyntax);
    switch (*p_) {
      case '"': case '{': case '[': case 't': case 'f': case 'n': case '-':
      case '0': case '1': case '2': case '3': case '4':
      case '5': case '6': case '7': case '8': case '9':
        return fail(ParseError::kShape);
      default:
        return fail(ParseError::kSyntax);
    }
  }

  const char* begin_;
  const char* p_;
  const char* end_;
  ParseError err_ = ParseError::kOk;
  const char* err_at_ = nullptr;
};

ParseError from_decimal(DecimalError e) noexcept {
  switch (e) {
    case DecimalError::kOk: return ParseError::kOk;
    case DecimalError::kSyntax: return ParseError::kShape;  // a string, but not a decimal
    case DecimalError::kPrecision: return ParseError::kPrecision;
    case DecimalError::kOverflow: return ParseError::kOverflow;
  }
  return ParseError::kShape;
}

// A price or size seen before its scale is known.
struct RawLevel {
  std::string_view px, sz;
  const char* at = nullptr;  // for error offsets
  std::uint32_t n = 0;
};

bool convert(Cursor& c, const RawLevel& raw, Scale scale, Level& out) noexcept {
  std::uint64_t px = 0;
  std::uint64_t sz = 0;
  DecimalError e = parse_decimal(raw.px, scale.px_decimals, kMaxPx, px);
  if (e != DecimalError::kOk) return c.fail_at(raw.at, from_decimal(e));
  e = parse_decimal(raw.sz, scale.sz_decimals, UINT64_MAX, sz);
  if (e != DecimalError::kOk) return c.fail_at(raw.at, from_decimal(e));
  out.px = static_cast<std::int64_t>(px);
  out.sz = sz;
  out.n = raw.n;
  return true;
}

bool coin_value(Cursor& c, const CoinTable& coins, CoinId& out) noexcept {
  const char* const at = c.pos();
  std::string_view s;
  if (!c.string(s)) return false;
  const int id = coins.find(s);
  if (id < 0) return c.fail_at(at, ParseError::kUnknownCoin);
  out = static_cast<CoinId>(id);
  return true;
}

// WsLevel: {"px": string, "sz": string, "n": number}
bool level(Cursor& c, RawLevel& out) noexcept {
  out.at = c.pos();
  if (!c.expect('{')) return false;
  if (c.peek() == '}') return c.fail(ParseError::kShape);
  unsigned seen = 0;
  bool more = true;
  while (more) {
    std::string_view k;
    if (!c.key(k)) return false;
    unsigned bit = 0;
    if (k == "px") {
      bit = 1;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!c.string(out.px)) return false;
    } else if (k == "sz") {
      bit = 2;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!c.string(out.sz)) return false;
    } else if (k == "n") {
      bit = 4;
      if (seen & bit) return c.fail(ParseError::kShape);
      std::uint64_t n = 0;
      if (!c.uint(UINT32_MAX, n)) return false;
      out.n = static_cast<std::uint32_t>(n);
    } else {
      return c.fail(ParseError::kShape);
    }
    seen |= bit;
    if (!c.member_end(more)) return false;
  }
  if (seen != 7) return c.fail(ParseError::kShape);
  return true;
}

// Array<WsLevel>, at most kMaxBookLevels.
bool level_array(Cursor& c, std::array<RawLevel, kMaxBookLevels>& out, std::uint8_t& count) noexcept {
  if (!c.expect('[')) return false;
  count = 0;
  if (c.accept(']')) return true;
  bool more = true;
  while (more) {
    if (count == kMaxBookLevels) return c.fail(ParseError::kTooManyLevels);
    if (!level(c, out[count])) return false;
    ++count;
    if (!c.element_end(more)) return false;
  }
  return true;
}

// WsBook: {"coin": string, "levels": [bids, asks], "time": number}
bool l2book(Cursor& c, const CoinTable& coins, L2Book& out) noexcept {
  std::array<RawLevel, kMaxBookLevels> bids;
  std::array<RawLevel, kMaxBookLevels> asks;
  std::uint8_t n_bids = 0;
  std::uint8_t n_asks = 0;
  if (!c.expect('{')) return false;
  if (c.peek() == '}') return c.fail(ParseError::kShape);
  unsigned seen = 0;
  bool more = true;
  while (more) {
    std::string_view k;
    if (!c.key(k)) return false;
    unsigned bit = 0;
    if (k == "coin") {
      bit = 1;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!coin_value(c, coins, out.coin)) return false;
    } else if (k == "levels") {
      bit = 2;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!c.expect('[') || !level_array(c, bids, n_bids) || !c.expect(',') ||
          !level_array(c, asks, n_asks)) {
        return false;
      }
      // Exactly two sides.
      if (c.peek() == ',') return c.fail(ParseError::kShape);
      if (!c.expect(']')) return false;
    } else if (k == "time") {
      bit = 4;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!c.uint(UINT64_MAX, out.time)) return false;
    } else {
      return c.fail(ParseError::kShape);
    }
    seen |= bit;
    if (!c.member_end(more)) return false;
  }
  if (seen != 7) return c.fail(ParseError::kShape);
  const Scale scale = coins.scale(out.coin);
  for (std::uint8_t i = 0; i < n_bids; ++i) {
    if (!convert(c, bids[i], scale, out.bids[i])) return false;
  }
  for (std::uint8_t i = 0; i < n_asks; ++i) {
    if (!convert(c, asks[i], scale, out.asks[i])) return false;
  }
  out.n_bids = n_bids;
  out.n_asks = n_asks;
  return true;
}

// WsLevel | null
bool optional_level(Cursor& c, RawLevel& out, bool& present) noexcept {
  if (c.peek() == 'n') {
    present = false;
    return c.null_literal();
  }
  present = true;
  return level(c, out);
}

// WsBbo: {"coin": string, "time": number, "bbo": [WsLevel|null, WsLevel|null]}
bool bbo(Cursor& c, const CoinTable& coins, Bbo& out) noexcept {
  RawLevel bid;
  RawLevel ask;
  bool has_bid = false;
  bool has_ask = false;
  if (!c.expect('{')) return false;
  if (c.peek() == '}') return c.fail(ParseError::kShape);
  unsigned seen = 0;
  bool more = true;
  while (more) {
    std::string_view k;
    if (!c.key(k)) return false;
    unsigned bit = 0;
    if (k == "coin") {
      bit = 1;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!coin_value(c, coins, out.coin)) return false;
    } else if (k == "time") {
      bit = 2;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!c.uint(UINT64_MAX, out.time)) return false;
    } else if (k == "bbo") {
      bit = 4;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!c.expect('[') || !optional_level(c, bid, has_bid) || !c.expect(',') ||
          !optional_level(c, ask, has_ask)) {
        return false;
      }
      if (c.peek() == ',') return c.fail(ParseError::kShape);
      if (!c.expect(']')) return false;
    } else {
      return c.fail(ParseError::kShape);
    }
    seen |= bit;
    if (!c.member_end(more)) return false;
  }
  if (seen != 7) return c.fail(ParseError::kShape);
  const Scale scale = coins.scale(out.coin);
  if (has_bid && !convert(c, bid, scale, out.bid)) return false;
  if (has_ask && !convert(c, ask, scale, out.ask)) return false;
  out.has_bid = has_bid;
  out.has_ask = has_ask;
  return true;
}

// WsTrade: {"coin", "side", "px", "sz", "hash", "time", "tid", "users"}
bool trade(Cursor& c, const CoinTable& coins, Trade& out) noexcept {
  RawLevel raw;
  raw.at = c.pos();
  if (!c.expect('{')) return false;
  if (c.peek() == '}') return c.fail(ParseError::kShape);
  unsigned seen = 0;
  bool more = true;
  while (more) {
    std::string_view k;
    if (!c.key(k)) return false;
    unsigned bit = 0;
    if (k == "coin") {
      bit = 1;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!coin_value(c, coins, out.coin)) return false;
    } else if (k == "side") {
      bit = 2;
      if (seen & bit) return c.fail(ParseError::kShape);
      std::string_view s;
      if (!c.string(s)) return false;
      if (s == "B") {
        out.side = Side::kBid;
      } else if (s == "A") {
        out.side = Side::kAsk;
      } else {
        return c.fail(ParseError::kShape);
      }
    } else if (k == "px") {
      bit = 4;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!c.string(raw.px)) return false;
    } else if (k == "sz") {
      bit = 8;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!c.string(raw.sz)) return false;
    } else if (k == "hash") {
      bit = 16;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!c.hex(out.hash)) return false;
    } else if (k == "time") {
      bit = 32;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!c.uint(UINT64_MAX, out.time)) return false;
    } else if (k == "tid") {
      bit = 64;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!c.uint(UINT64_MAX, out.tid)) return false;
    } else if (k == "users") {
      bit = 128;
      if (seen & bit) return c.fail(ParseError::kShape);
      if (!c.expect('[') || !c.hex(out.buyer) || !c.expect(',') || !c.hex(out.seller)) return false;
      if (c.peek() == ',') return c.fail(ParseError::kShape);
      if (!c.expect(']')) return false;
    } else {
      return c.fail(ParseError::kShape);
    }
    seen |= bit;
    if (!c.member_end(more)) return false;
  }
  if (seen != 255) return c.fail(ParseError::kShape);
  Level lv;
  if (!convert(c, raw, coins.scale(out.coin), lv)) return false;
  out.px = lv.px;
  out.sz = lv.sz;
  return true;
}

// WsTrade[]
bool trades(Cursor& c, const CoinTable& coins, Message& out) noexcept {
  out.trade_count = 0;
  if (!c.expect('[')) return false;
  if (c.accept(']')) return true;
  bool more = true;
  while (more) {
    if (out.trade_count == out.trade_buf.size()) return c.fail(ParseError::kTooManyTrades);
    if (!trade(c, coins, out.trade_buf[out.trade_count])) return false;
    ++out.trade_count;
    if (!c.element_end(more)) return false;
  }
  return true;
}

}  // namespace

ParseResult parse_message(std::string_view json, const CoinTable& coins, Message& out) noexcept {
  Cursor c(json);
  out.channel = Channel::kNone;
  std::string_view k;
  std::string_view channel;
  if (!c.expect('{') || !c.key(k)) return c.result();
  if (k != "channel") {
    c.fail(ParseError::kShape);
    return c.result();
  }
  if (!c.string(channel)) return c.result();

  Channel ch = Channel::kNone;
  if (channel == "l2Book") {
    ch = Channel::kL2Book;
  } else if (channel == "trades") {
    ch = Channel::kTrades;
  } else if (channel == "bbo") {
    ch = Channel::kBbo;
  } else {
    c.fail(ParseError::kUnsupportedChannel);
    return c.result();
  }

  if (!c.expect(',') || !c.key(k)) return c.result();
  if (k != "data") {
    c.fail(ParseError::kShape);
    return c.result();
  }
  bool ok = false;
  switch (ch) {
    case Channel::kL2Book: ok = l2book(c, coins, out.book); break;
    case Channel::kTrades: ok = trades(c, coins, out); break;
    case Channel::kBbo: ok = bbo(c, coins, out.bbo); break;
    case Channel::kNone: break;
  }
  if (!ok) return c.result();
  if (c.peek() == ',') {
    c.fail(ParseError::kShape);  // a third envelope key
    return c.result();
  }
  if (!c.expect('}')) return c.result();
  if (!c.at_end()) {
    c.fail(ParseError::kSyntax);
    return c.result();
  }
  out.channel = ch;
  return c.result();
}

}  // namespace lobwire::hl
