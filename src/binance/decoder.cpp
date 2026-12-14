// Hand-written decoder for Binance spot SBE market data stream events.
//
// One forward pass. Every length read from the wire is checked against the
// bytes that remain before anything is read through it, and every
// multiplication of a count by a block length is done as a division instead,
// so no length on the wire can overflow an offset.
//
// Fields are read with std::memcpy into a local integer, which is the
// defined-behavior way to read an unaligned value; GCC and Clang compile it to
// a single load on x86-64 and AArch64.
//
// Hot path: everything in this file except to_string and same_message. No
// allocation, no exceptions, no locks.

#include <lobwire/binance/sbe.hpp>

#include <cstring>

namespace lobwire::binance {

const char* to_string(DecodeError e) noexcept {
  switch (e) {
    case DecodeError::kOk: return "ok";
    case DecodeError::kTruncated: return "truncated";
    case DecodeError::kTrailingBytes: return "trailing bytes";
    case DecodeError::kSchemaId: return "schema id";
    case DecodeError::kSchemaVersion: return "schema version";
    case DecodeError::kUnknownTemplate: return "unknown template";
    case DecodeError::kBlockLength: return "block length";
    case DecodeError::kGroupCount: return "group count";
    case DecodeError::kBadEnum: return "bad enum";
    case DecodeError::kEmptySymbol: return "empty symbol";
    case DecodeError::kTooManyEntries: return "too many entries";
  }
  return "?";
}

namespace {

// The small shared steps (block, group, symbol) are forced inline: GCC kept
// read_symbol out of line (four callers), and the call cost about 12
// instructions per frame. See "Profile-driven changes" in docs/BINANCE_SBE.md.
#define LOBWIRE_INLINE [[gnu::always_inline]] inline

template <typename T>
T load(const std::byte* p) noexcept {
  T v;
  std::memcpy(&v, p, sizeof v);
  return v;
}

class Reader {
 public:
  explicit Reader(std::span<const std::byte> s) noexcept : begin_(s.data()), size_(s.size()) {}

  std::size_t pos() const noexcept { return pos_; }
  std::size_t remaining() const noexcept { return size_ - pos_; }
  const std::byte* here() const noexcept { return begin_ + pos_; }
  void skip(std::size_t n) noexcept { pos_ += n; }  // caller checked remaining()

  DecodeResult fail(DecodeError e) const noexcept { return {e, static_cast<std::uint32_t>(pos_)}; }

 private:
  const std::byte* begin_;
  std::size_t size_;
  std::size_t pos_ = 0;
};

// Root block: needs at least `min` bytes in the schema and `block` on the
// wire. Returns a pointer to its start and advances past all `block` bytes.
LOBWIRE_INLINE bool take_block(Reader& r, std::size_t block, std::size_t min, const std::byte*& p, DecodeError& err) noexcept {
  if (block < min) {
    err = DecodeError::kBlockLength;
    return false;
  }
  if (r.remaining() < block) {
    err = DecodeError::kTruncated;
    return false;
  }
  p = r.here();
  r.skip(block);
  return true;
}

// groupSize16Encoding followed by `count` entries of {price, qty}.
LOBWIRE_INLINE DecodeResult read_levels(Reader& r, std::span<Level> buf, std::size_t& count) noexcept {
  if (r.remaining() < wire::kGroup16HeaderLen) return r.fail(DecodeError::kTruncated);
  const std::size_t block = load<std::uint16_t>(r.here());
  const std::size_t n = load<std::uint16_t>(r.here() + 2);
  if (block < wire::kLevelEntryLen) return r.fail(DecodeError::kBlockLength);
  r.skip(wire::kGroup16HeaderLen);
  if (n > r.remaining() / block) return r.fail(DecodeError::kTruncated);
  if (n > buf.size()) return r.fail(DecodeError::kTooManyEntries);
  const std::byte* p = r.here();
  for (std::size_t i = 0; i < n; ++i, p += block) {
    buf[i].price = load<std::int64_t>(p);
    buf[i].qty = load<std::int64_t>(p + 8);
  }
  r.skip(n * block);
  count = n;
  return {};
}

// varString8 symbol, then end of input.
LOBWIRE_INLINE DecodeResult read_symbol(Reader& r, std::string_view& symbol) noexcept {
  if (r.remaining() < 1) return r.fail(DecodeError::kTruncated);
  const std::size_t len = load<std::uint8_t>(r.here());
  if (len == 0) return r.fail(DecodeError::kEmptySymbol);
  r.skip(1);
  if (r.remaining() < len) return r.fail(DecodeError::kTruncated);
  symbol = std::string_view(reinterpret_cast<const char*>(r.here()), len);
  r.skip(len);
  if (r.remaining() != 0) return r.fail(DecodeError::kTrailingBytes);
  return {DecodeError::kOk, static_cast<std::uint32_t>(r.pos())};
}

DecodeResult decode_trades(Reader& r, std::size_t block, Message& out) noexcept {
  const std::byte* b = nullptr;
  DecodeError err{};
  if (!take_block(r, block, wire::kTradesRootLen, b, err)) return r.fail(err);
  out.event_time = load<std::int64_t>(b);
  out.transact_time = load<std::int64_t>(b + 8);
  out.price_exponent = load<std::int8_t>(b + 16);
  out.qty_exponent = load<std::int8_t>(b + 17);

  if (r.remaining() < wire::kGroupHeaderLen) return r.fail(DecodeError::kTruncated);
  const std::size_t gblock = load<std::uint16_t>(r.here());
  const std::uint32_t n32 = load<std::uint32_t>(r.here() + 2);
  if (gblock < wire::kTradeEntryLen) return r.fail(DecodeError::kBlockLength);
  if (n32 > wire::kMaxNumInGroup) return r.fail(DecodeError::kGroupCount);
  r.skip(wire::kGroupHeaderLen);
  const std::size_t n = n32;
  if (n > r.remaining() / gblock) return r.fail(DecodeError::kTruncated);
  if (n > out.trade_buf.size()) return r.fail(DecodeError::kTooManyEntries);
  const std::byte* p = r.here();
  for (std::size_t i = 0; i < n; ++i, p += gblock) {
    const std::uint8_t maker = load<std::uint8_t>(p + 24);
    if (maker > 1) {
      r.skip(i * gblock + 24);
      return r.fail(DecodeError::kBadEnum);
    }
    Trade& t = out.trade_buf[i];
    t.id = load<std::int64_t>(p);
    t.price = load<std::int64_t>(p + 8);
    t.qty = load<std::int64_t>(p + 16);
    t.is_buyer_maker = maker != 0;
  }
  r.skip(n * gblock);
  out.trade_count = n;
  return read_symbol(r, out.symbol);
}

DecodeResult decode_best_bid_ask(Reader& r, std::size_t block, Message& out) noexcept {
  const std::byte* b = nullptr;
  DecodeError err{};
  if (!take_block(r, block, wire::kBestBidAskRootLen, b, err)) return r.fail(err);
  out.event_time = load<std::int64_t>(b);
  out.book_update_id = load<std::int64_t>(b + 8);
  out.price_exponent = load<std::int8_t>(b + 16);
  out.qty_exponent = load<std::int8_t>(b + 17);
  out.bid.price = load<std::int64_t>(b + 18);
  out.bid.qty = load<std::int64_t>(b + 26);
  out.ask.price = load<std::int64_t>(b + 34);
  out.ask.qty = load<std::int64_t>(b + 42);
  return read_symbol(r, out.symbol);
}

DecodeResult decode_depth(Reader& r, std::size_t block, bool diff, Message& out) noexcept {
  const std::byte* b = nullptr;
  DecodeError err{};
  const std::size_t min = diff ? wire::kDepthDiffRootLen : wire::kDepthSnapshotRootLen;
  if (!take_block(r, block, min, b, err)) return r.fail(err);
  out.event_time = load<std::int64_t>(b);
  std::size_t at = 8;
  if (diff) {
    out.first_book_update_id = load<std::int64_t>(b + 8);
    out.last_book_update_id = load<std::int64_t>(b + 16);
    at = 24;
  } else {
    out.book_update_id = load<std::int64_t>(b + 8);
    at = 16;
  }
  out.price_exponent = load<std::int8_t>(b + at);
  out.qty_exponent = load<std::int8_t>(b + at + 1);

  DecodeResult res = read_levels(r, out.bid_buf, out.bid_count);
  if (!res.ok()) return res;
  res = read_levels(r, out.ask_buf, out.ask_count);
  if (!res.ok()) return res;
  return read_symbol(r, out.symbol);
}

}  // namespace

DecodeResult decode(std::span<const std::byte> frame, Message& out) noexcept {
  Reader r(frame);
  if (r.remaining() < wire::kHeaderLen) return r.fail(DecodeError::kTruncated);
  const std::byte* h = r.here();
  const std::size_t block = load<std::uint16_t>(h);
  const std::uint16_t tmpl = load<std::uint16_t>(h + 2);
  const std::uint16_t schema = load<std::uint16_t>(h + 4);
  const std::uint16_t version = load<std::uint16_t>(h + 6);
  if (schema != kSchemaId) return r.fail(DecodeError::kSchemaId);
  if (version != kSchemaVersion) return r.fail(DecodeError::kSchemaVersion);
  r.skip(wire::kHeaderLen);

  switch (static_cast<TemplateId>(tmpl)) {
    case TemplateId::kTrades:
      out.type = TemplateId::kTrades;
      return decode_trades(r, block, out);
    case TemplateId::kBestBidAsk:
      out.type = TemplateId::kBestBidAsk;
      return decode_best_bid_ask(r, block, out);
    case TemplateId::kDepthSnapshot:
      out.type = TemplateId::kDepthSnapshot;
      return decode_depth(r, block, false, out);
    case TemplateId::kDepthDiff:
      out.type = TemplateId::kDepthDiff;
      return decode_depth(r, block, true, out);
  }
  return {DecodeError::kUnknownTemplate, 2};
}

bool same_message(const Message& a, const Message& b) noexcept {
  if (a.type != b.type || a.symbol != b.symbol || a.event_time != b.event_time ||
      a.price_exponent != b.price_exponent || a.qty_exponent != b.qty_exponent) {
    return false;
  }
  auto same_levels = [](std::span<const Level> x, std::span<const Level> y) {
    if (x.size() != y.size()) return false;
    for (std::size_t i = 0; i < x.size(); ++i) {
      if (!(x[i] == y[i])) return false;
    }
    return true;
  };
  switch (a.type) {
    case TemplateId::kTrades: {
      if (a.transact_time != b.transact_time || a.trade_count != b.trade_count) return false;
      for (std::size_t i = 0; i < a.trade_count; ++i) {
        if (!(a.trades()[i] == b.trades()[i])) return false;
      }
      return true;
    }
    case TemplateId::kBestBidAsk:
      return a.book_update_id == b.book_update_id && a.bid == b.bid && a.ask == b.ask;
    case TemplateId::kDepthSnapshot:
      return a.book_update_id == b.book_update_id && same_levels(a.bids(), b.bids()) &&
             same_levels(a.asks(), b.asks());
    case TemplateId::kDepthDiff:
      return a.first_book_update_id == b.first_book_update_id &&
             a.last_book_update_id == b.last_book_update_id && same_levels(a.bids(), b.bids()) &&
             same_levels(a.asks(), b.asks());
  }
  return false;
}

}  // namespace lobwire::binance
