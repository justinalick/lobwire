// Hand-written Binance SBE decoder (src/binance/decoder.cpp).
//
// Three kinds of test:
//   - the fixture oracle: every committed synthetic frame decodes to the
//     integers the Python generator computed before encoding;
//   - a small C++ encoder (below) that re-encodes each expected message and
//     must reproduce the generator's bytes exactly, then varies what SBE lets
//     an encoder vary (longer blocks) to check the decoder honors it;
//   - one hand-made frame per rejection rule, plus a property test that every
//     strict prefix of every fixture is rejected as truncated.

#include <lobwire/binance/sbe.hpp>

#include "support/binance_fixtures.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <deque>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace lobwire::binance;
using lobwire::binance::fixtures::Expected;
using lobwire::binance::fixtures::Frame;
using lobwire::binance::fixtures::Output;

const std::string kDir = LOBWIRE_FIXTURE_DIR "/binance";

const std::vector<Frame>& Frames() {
  static const std::vector<Frame> f = fixtures::load_frames(kDir + "/frames.hex");
  return f;
}
const std::deque<Expected>& Expect() {
  static const std::deque<Expected> e = fixtures::load_expected(kDir + "/expected.txt");
  return e;
}

DecodeResult Decode(const Frame& f, Output& o) { return decode(f, o.msg); }

DecodeError Err(const Frame& f) {
  Output o;
  return Decode(f, o).error;
}

// ---- A minimal encoder, written from the schema like the generator. ----

template <typename T>
void put(Frame& f, T v) {
  const std::size_t at = f.size();
  f.resize(at + sizeof v);
  std::memcpy(f.data() + at, &v, sizeof v);
}

void pad(Frame& f, std::size_t n) { f.insert(f.end(), n, std::byte{0xAB}); }

struct Extra {
  std::size_t root = 0;   // bytes appended to the root block
  std::size_t entry = 0;  // bytes appended to every group entry
};

void put_levels(Frame& f, std::span<const Level> lv, Extra x) {
  put<std::uint16_t>(f, static_cast<std::uint16_t>(wire::kLevelEntryLen + x.entry));
  put<std::uint16_t>(f, static_cast<std::uint16_t>(lv.size()));
  for (const Level& l : lv) {
    put(f, l.price);
    put(f, l.qty);
    pad(f, x.entry);
  }
}

Frame Encode(const Message& m, Extra x = {}) {
  std::size_t root = 0;
  switch (m.type) {
    case TemplateId::kTrades: root = wire::kTradesRootLen; break;
    case TemplateId::kBestBidAsk: root = wire::kBestBidAskRootLen; break;
    case TemplateId::kDepthSnapshot: root = wire::kDepthSnapshotRootLen; break;
    case TemplateId::kDepthDiff: root = wire::kDepthDiffRootLen; break;
  }
  Frame f;
  put<std::uint16_t>(f, static_cast<std::uint16_t>(root + x.root));
  put<std::uint16_t>(f, static_cast<std::uint16_t>(m.type));
  put<std::uint16_t>(f, kSchemaId);
  put<std::uint16_t>(f, kSchemaVersion);
  put(f, m.event_time);
  switch (m.type) {
    case TemplateId::kTrades:
      put(f, m.transact_time);
      put(f, m.price_exponent);
      put(f, m.qty_exponent);
      pad(f, x.root);
      put<std::uint16_t>(f, static_cast<std::uint16_t>(wire::kTradeEntryLen + x.entry));
      put<std::uint32_t>(f, static_cast<std::uint32_t>(m.trade_count));
      for (const Trade& t : m.trades()) {
        put(f, t.id);
        put(f, t.price);
        put(f, t.qty);
        put<std::uint8_t>(f, t.is_buyer_maker ? 1 : 0);
        pad(f, x.entry);
      }
      break;
    case TemplateId::kBestBidAsk:
      put(f, m.book_update_id);
      put(f, m.price_exponent);
      put(f, m.qty_exponent);
      put(f, m.bid.price);
      put(f, m.bid.qty);
      put(f, m.ask.price);
      put(f, m.ask.qty);
      pad(f, x.root);
      break;
    case TemplateId::kDepthSnapshot:
    case TemplateId::kDepthDiff:
      if (m.type == TemplateId::kDepthDiff) {
        put(f, m.first_book_update_id);
        put(f, m.last_book_update_id);
      } else {
        put(f, m.book_update_id);
      }
      put(f, m.price_exponent);
      put(f, m.qty_exponent);
      pad(f, x.root);
      put_levels(f, m.bids(), x);
      put_levels(f, m.asks(), x);
      break;
  }
  put<std::uint8_t>(f, static_cast<std::uint8_t>(m.symbol.size()));
  for (char c : m.symbol) f.push_back(static_cast<std::byte>(c));
  return f;
}

const Expected& FirstOf(TemplateId t) {
  for (const Expected& e : Expect()) {
    if (e.msg.type == t) return e;
  }
  throw std::runtime_error("template missing from fixtures");
}

void SetU16(Frame& f, std::size_t at, std::uint16_t v) { std::memcpy(f.data() + at, &v, 2); }
void SetU32(Frame& f, std::size_t at, std::uint32_t v) { std::memcpy(f.data() + at, &v, 4); }

constexpr TemplateId kAll[] = {TemplateId::kTrades, TemplateId::kBestBidAsk, TemplateId::kDepthSnapshot,
                               TemplateId::kDepthDiff};

// ---- Fixture oracle ----

TEST(BinanceSbe, FixturesMatchGeneratorOracle) {
  ASSERT_EQ(Frames().size(), Expect().size());
  ASSERT_GE(Frames().size(), 100u);
  std::set<TemplateId> seen;
  Output o;
  for (std::size_t i = 0; i < Frames().size(); ++i) {
    const DecodeResult r = Decode(Frames()[i], o);
    ASSERT_TRUE(r.ok()) << "frame " << i << ": " << to_string(r.error) << " at " << r.offset;
    EXPECT_EQ(r.offset, Frames()[i].size()) << "frame " << i;
    EXPECT_TRUE(same_message(o.msg, Expect()[i].msg)) << "frame " << i;
    seen.insert(o.msg.type);
  }
  EXPECT_EQ(seen.size(), 4u) << "fixtures must cover every template";
}

TEST(BinanceSbe, TestEncoderReproducesGeneratorBytes) {
  for (std::size_t i = 0; i < Frames().size(); ++i) {
    EXPECT_EQ(Encode(Expect()[i].msg), Frames()[i]) << "frame " << i;
  }
}

TEST(BinanceSbe, NonAsciiSymbolPassesThroughAsUtf8) {
  Output o;
  bool found = false;
  for (const Frame& f : Frames()) {
    ASSERT_TRUE(Decode(f, o).ok());
    if (o.msg.symbol == "\xE5\xB8\x81\xE5\xAE\x89\xE4\xBA\xBA\xE7\x94\x9F" "USDT") found = true;
  }
  EXPECT_TRUE(found);
}

TEST(BinanceSbe, UnalignedInputDecodesTheSame) {
  // Under UBSan this also proves no misaligned typed loads.
  Output a;
  Output b;
  for (const Frame& f : Frames()) {
    Frame shifted(f.size() + 1);
    std::memcpy(shifted.data() + 1, f.data(), f.size());
    ASSERT_TRUE(Decode(f, a).ok());
    ASSERT_TRUE(decode(std::span<const std::byte>(shifted).subspan(1), b.msg).ok());
    EXPECT_TRUE(same_message(a.msg, b.msg));
  }
}

// ---- What SBE lets an encoder vary ----

TEST(BinanceSbe, LongerBlocksOnTheWireAreHonored) {
  for (TemplateId t : kAll) {
    const Expected& e = FirstOf(t);
    for (Extra x : {Extra{1, 0}, Extra{7, 0}, Extra{0, 3}, Extra{13, 8}}) {
      Output o;
      const Frame f = Encode(e.msg, x);
      const DecodeResult r = Decode(f, o);
      ASSERT_TRUE(r.ok()) << static_cast<int>(t) << " root+" << x.root << " entry+" << x.entry << ": "
                          << to_string(r.error);
      EXPECT_TRUE(same_message(o.msg, e.msg));
    }
  }
}

TEST(BinanceSbe, EmptyGroupsAreValid) {
  Message m = FirstOf(TemplateId::kDepthDiff).msg;
  m.bid_count = 0;
  m.ask_count = 0;
  Output o;
  const Frame fm = Encode(m);  // o.msg.symbol points into the frame: keep it alive
  ASSERT_TRUE(Decode(fm, o).ok());
  EXPECT_TRUE(same_message(o.msg, m));

  Message t = FirstOf(TemplateId::kTrades).msg;
  t.trade_count = 0;
  const Frame ft = Encode(t);
  ASSERT_TRUE(Decode(ft, o).ok());
  EXPECT_TRUE(same_message(o.msg, t));
}

// ---- Rejections ----

TEST(BinanceSbe, EveryStrictPrefixIsTruncated) {
  Output o;
  for (const Frame& f : Frames()) {
    for (std::size_t n = 0; n < f.size(); ++n) {
      const DecodeResult r = decode(std::span<const std::byte>(f.data(), n), o.msg);
      ASSERT_EQ(r.error, DecodeError::kTruncated) << "prefix " << n << " of " << f.size();
    }
  }
}

TEST(BinanceSbe, TrailingBytesAreRejected) {
  for (TemplateId t : kAll) {
    Frame f = Encode(FirstOf(t).msg);
    f.push_back(std::byte{0});
    EXPECT_EQ(Err(f), DecodeError::kTrailingBytes);
  }
}

TEST(BinanceSbe, HeaderIsChecked) {
  const Frame good = Encode(FirstOf(TemplateId::kBestBidAsk).msg);
  Frame f = good;
  SetU16(f, 4, 2);
  EXPECT_EQ(Err(f), DecodeError::kSchemaId);
  f = good;
  SetU16(f, 4, 0);
  EXPECT_EQ(Err(f), DecodeError::kSchemaId);
  f = good;
  SetU16(f, 6, 1);
  EXPECT_EQ(Err(f), DecodeError::kSchemaVersion);
  for (std::uint16_t id : {0, 9999, 10004, 65535}) {
    f = good;
    SetU16(f, 2, id);
    EXPECT_EQ(Err(f), DecodeError::kUnknownTemplate) << id;
  }
}

TEST(BinanceSbe, ShortRootBlockIsRejected) {
  for (TemplateId t : kAll) {
    Frame f = Encode(FirstOf(t).msg);
    std::uint16_t block = 0;
    std::memcpy(&block, f.data(), 2);
    SetU16(f, 0, static_cast<std::uint16_t>(block - 1));
    EXPECT_EQ(Err(f), DecodeError::kBlockLength) << static_cast<int>(t);
    SetU16(f, 0, 0);
    EXPECT_EQ(Err(f), DecodeError::kBlockLength) << static_cast<int>(t);
  }
}

TEST(BinanceSbe, ShortGroupBlockIsRejected) {
  Frame f = Encode(FirstOf(TemplateId::kTrades).msg);
  const std::size_t g = wire::kHeaderLen + wire::kTradesRootLen;
  SetU16(f, g, wire::kTradeEntryLen - 1);
  EXPECT_EQ(Err(f), DecodeError::kBlockLength);
  SetU16(f, g, 0);
  EXPECT_EQ(Err(f), DecodeError::kBlockLength);

  for (TemplateId t : {TemplateId::kDepthSnapshot, TemplateId::kDepthDiff}) {
    Frame d = Encode(FirstOf(t).msg);
    const std::size_t root = t == TemplateId::kDepthDiff ? wire::kDepthDiffRootLen : wire::kDepthSnapshotRootLen;
    SetU16(d, wire::kHeaderLen + root, wire::kLevelEntryLen - 1);
    EXPECT_EQ(Err(d), DecodeError::kBlockLength);
  }
}

TEST(BinanceSbe, BuyerMakerMustBeZeroOrOne) {
  const Message& m = FirstOf(TemplateId::kTrades).msg;
  ASSERT_GE(m.trade_count, 1u);
  const std::size_t at = wire::kHeaderLen + wire::kTradesRootLen + wire::kGroupHeaderLen + 24;
  for (std::uint8_t v : {2, 255}) {
    Frame f = Encode(m);
    f[at] = static_cast<std::byte>(v);
    EXPECT_EQ(Err(f), DecodeError::kBadEnum) << int{v};
  }
}

TEST(BinanceSbe, EmptySymbolIsRejected) {
  Message m = FirstOf(TemplateId::kBestBidAsk).msg;
  m.symbol = {};
  EXPECT_EQ(Err(Encode(m)), DecodeError::kEmptySymbol);
}

TEST(BinanceSbe, GroupCountAboveSchemaMaxIsRejected) {
  Frame f = Encode(FirstOf(TemplateId::kTrades).msg);
  SetU32(f, wire::kHeaderLen + wire::kTradesRootLen + 2, 0x80000000u);
  EXPECT_EQ(Err(f), DecodeError::kGroupCount);
}

TEST(BinanceSbe, HugeCountsCannotOverflowOffsets) {
  // Largest legal count times largest block length is ~1.4e14 bytes; the
  // decoder must report truncation, not wrap or read.
  Frame f = Encode(FirstOf(TemplateId::kTrades).msg);
  const std::size_t g = wire::kHeaderLen + wire::kTradesRootLen;
  SetU16(f, g, 0xFFFF);
  SetU32(f, g + 2, wire::kMaxNumInGroup);
  EXPECT_EQ(Err(f), DecodeError::kTruncated);

  Frame d = Encode(FirstOf(TemplateId::kDepthDiff).msg);
  SetU16(d, wire::kHeaderLen + wire::kDepthDiffRootLen, 0xFFFF);
  SetU16(d, wire::kHeaderLen + wire::kDepthDiffRootLen + 2, 0xFFFF);
  EXPECT_EQ(Err(d), DecodeError::kTruncated);
}

TEST(BinanceSbe, GroupLargerThanCallerBufferIsRejectedNotTruncated) {
  const Message& snap = FirstOf(TemplateId::kDepthSnapshot).msg;
  ASSERT_EQ(snap.bid_count, 20u);
  const Frame f = Encode(snap);
  std::vector<Level> bids(20);
  std::vector<Level> asks(20);
  Message m;
  m.bid_buf = bids;
  m.ask_buf = asks;
  EXPECT_TRUE(decode(f, m).ok());  // exactly enough
  m.ask_buf = std::span<Level>(asks).first(19);
  EXPECT_EQ(decode(f, m).error, DecodeError::kTooManyEntries);

  const Message& tr = FirstOf(TemplateId::kTrades).msg;
  std::vector<Trade> tb(tr.trade_count);
  Message mt;
  mt.trade_buf = tb;
  EXPECT_TRUE(decode(Encode(tr), mt).ok());
  mt.trade_buf = std::span<Trade>(tb).first(tr.trade_count - 1);
  EXPECT_EQ(decode(Encode(tr), mt).error, DecodeError::kTooManyEntries);
}

}  // namespace
