// Specialized Hyperliquid parser (src/hl/parser.cpp).
//
// Two kinds of test: the fixture oracle, which checks every committed
// synthetic frame against integers computed independently by the fixture
// generator, and hand-written frames, one per rejection rule.

#include <lobwire/hl/messages.hpp>

#include "support/hl_fixtures.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace lobwire::hl;

const std::string kDir = LOBWIRE_FIXTURE_DIR "/hyperliquid";

CoinTable TestCoins() {
  CoinTable t;
  Scale s;
  perp_scale(5, s);
  t.add("BTC", s);  // px 1 decimal, sz 5
  perp_scale(2, s);
  t.add("SOL", s);  // px 4 decimals, sz 2
  return t;
}

struct Parsed {
  ParseResult r;
  Message m;
  std::vector<Trade> buf;
};

Parsed Parse(std::string_view json, std::size_t trade_cap = 64) {
  static const CoinTable coins = TestCoins();
  Parsed p;
  p.buf.resize(trade_cap);
  p.m.trade_buf = p.buf;
  p.r = parse_message(json, coins, p.m);
  return p;
}

ParseError Err(std::string_view json, std::size_t trade_cap = 64) {
  return Parse(json, trade_cap).r.error;
}

std::array<std::uint8_t, 32> Hex32(const std::string& s) {
  std::array<std::uint8_t, 32> out{};
  for (std::size_t i = 0; i < 32; ++i) out[i] = static_cast<std::uint8_t>(std::stoul(s.substr(2 * i, 2), nullptr, 16));
  return out;
}
std::array<std::uint8_t, 20> Hex20(const std::string& s) {
  std::array<std::uint8_t, 20> out{};
  for (std::size_t i = 0; i < 20; ++i) out[i] = static_cast<std::uint8_t>(std::stoul(s.substr(2 * i, 2), nullptr, 16));
  return out;
}

// ---------------------------------------------------------------------------
// Fixture oracle.

TEST(HlParser, EveryFixtureMatchesTheGeneratorsIntegers) {
  const CoinTable coins = lobwire::hl::testing::load_coins(kDir + "/coins.txt");
  const auto frames = lobwire::hl::testing::read_lines(kDir + "/messages.jsonl");
  const auto expected = lobwire::hl::testing::read_lines(kDir + "/expected.txt");
  ASSERT_EQ(frames.size(), expected.size());
  ASSERT_GT(frames.size(), 500u);

  std::vector<Trade> buf(256);
  Message m;
  m.trade_buf = buf;
  std::size_t books = 0, trade_msgs = 0, bbos = 0, trades = 0;
  for (std::size_t i = 0; i < frames.size(); ++i) {
    SCOPED_TRACE("frame " + std::to_string(i));
    const ParseResult r = parse_message(frames[i], coins, m);
    ASSERT_TRUE(r.ok()) << to_string(r.error) << " at " << r.offset;
    std::istringstream ex(expected[i]);
    std::string kind;
    ex >> kind;
    auto coin_id = [&](const std::string& name) { return static_cast<CoinId>(coins.find(name)); };
    auto read_level = [&](Level& lv) { ex >> lv.px >> lv.sz >> lv.n; };
    if (kind == "L") {
      ++books;
      ASSERT_EQ(m.channel, Channel::kL2Book);
      std::string coin;
      L2Book want;
      unsigned nb = 0, na = 0;
      ex >> coin >> want.time >> nb >> na;
      want.coin = coin_id(coin);
      want.n_bids = static_cast<std::uint8_t>(nb);
      want.n_asks = static_cast<std::uint8_t>(na);
      for (unsigned j = 0; j < nb; ++j) read_level(want.bids[j]);
      for (unsigned j = 0; j < na; ++j) read_level(want.asks[j]);
      EXPECT_TRUE(m.book == want);
    } else if (kind == "B") {
      ++bbos;
      ASSERT_EQ(m.channel, Channel::kBbo);
      std::string coin;
      Bbo want;
      ex >> coin >> want.time;
      want.coin = coin_id(coin);
      for (int side = 0; side < 2; ++side) {
        Level& lv = side == 0 ? want.bid : want.ask;
        bool& has = side == 0 ? want.has_bid : want.has_ask;
        if (ex.peek() == ' ') ex.get();
        if (ex.peek() == '-') {
          ex.get();
          has = false;
        } else {
          has = true;
          read_level(lv);
        }
      }
      EXPECT_TRUE(m.bbo == want);
    } else {
      ++trade_msgs;
      ASSERT_EQ(kind, "T");
      ASSERT_EQ(m.channel, Channel::kTrades);
      std::size_t count = 0;
      ex >> count;
      ASSERT_EQ(m.trade_count, count);
      for (std::size_t j = 0; j < count; ++j) {
        std::string coin, side, hash, buyer, seller;
        Trade want;
        ex >> coin >> side >> want.px >> want.sz >> want.time >> want.tid >> hash >> buyer >> seller;
        want.coin = coin_id(coin);
        want.side = side == "B" ? Side::kBid : Side::kAsk;
        want.hash = Hex32(hash);
        want.buyer = Hex20(buyer);
        want.seller = Hex20(seller);
        EXPECT_TRUE(m.trades()[j] == want) << "trade " << j;
        ++trades;
      }
    }
  }
  // The corpus must exercise every channel.
  EXPECT_GT(books, 0u);
  EXPECT_GT(bbos, 0u);
  EXPECT_GT(trade_msgs, 0u);
  EXPECT_GT(trades, trade_msgs);
}

// ---------------------------------------------------------------------------
// Hand-written frames.

constexpr std::string_view kHash = "0x00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
constexpr std::string_view kUser1 = "0x0102030405060708090a0b0c0d0e0f1011121314";
constexpr std::string_view kUser2 = "0xa1a2a3a4a5a6a7a8a9aaabacadaeafb0b1b2b3b4";

std::string TradeObj(std::string_view px = "97000.5", std::string_view extra = "") {
  return std::string(R"({"coin":"BTC","side":"B","px":")") + std::string(px) +
         R"(","sz":"0.00017","hash":")" + std::string(kHash) + R"(","time":1781000000000,"tid":12345,"users":[")" +
         std::string(kUser1) + R"(",")" + std::string(kUser2) + "\"]" + std::string(extra) + "}";
}

std::string Trades(const std::string& body) { return R"({"channel":"trades","data":[)" + body + "]}"; }

TEST(HlParser, ParsesATrade) {
  const auto p = Parse(Trades(TradeObj()));
  ASSERT_TRUE(p.r.ok()) << to_string(p.r.error);
  ASSERT_EQ(p.m.channel, Channel::kTrades);
  ASSERT_EQ(p.m.trade_count, 1u);
  const Trade& t = p.m.trades()[0];
  EXPECT_EQ(t.coin, 0);
  EXPECT_EQ(t.side, Side::kBid);
  EXPECT_EQ(t.px, 970005);
  EXPECT_EQ(t.sz, 17u);
  EXPECT_EQ(t.time, 1781000000000u);
  EXPECT_EQ(t.tid, 12345u);
  EXPECT_EQ(t.hash[0], 0x00);
  EXPECT_EQ(t.hash[31], 0xff);
  EXPECT_EQ(t.buyer[0], 0x01);
  EXPECT_EQ(t.seller[19], 0xb4);
}

TEST(HlParser, KeysInAnyOrderAndWhitespace) {
  const std::string a = R"({"channel":"bbo","data":{"coin":"SOL","time":5,"bbo":[{"px":"190.1234","sz":"1.5","n":2},null]}})";
  const std::string b =
      " { \"channel\" : \"bbo\" ,\n\"data\":{ \"bbo\" : [ { \"n\" : 2 , \"sz\" : \"1.50\" , \"px\" : \"190.1234\" } , null ] ,"
      " \"time\":5,\"coin\":\"SOL\" } }\r\n";
  const auto pa = Parse(a);
  const auto pb = Parse(b);
  ASSERT_TRUE(pa.r.ok()) << to_string(pa.r.error);
  ASSERT_TRUE(pb.r.ok()) << to_string(pb.r.error) << " at " << pb.r.offset;
  EXPECT_TRUE(pa.m.bbo == pb.m.bbo);
  EXPECT_EQ(pa.m.bbo.coin, 1);
  EXPECT_TRUE(pa.m.bbo.has_bid);
  EXPECT_FALSE(pa.m.bbo.has_ask);
  EXPECT_EQ(pa.m.bbo.bid.px, 1901234);
  EXPECT_EQ(pa.m.bbo.bid.sz, 150u);
}

TEST(HlParser, EmptyBookSidesAndEmptyTrades) {
  const auto p = Parse(R"({"channel":"l2Book","data":{"coin":"BTC","time":1,"levels":[[],[]]}})");
  ASSERT_TRUE(p.r.ok());
  EXPECT_EQ(p.m.book.n_bids, 0);
  EXPECT_EQ(p.m.book.n_asks, 0);
  const auto t = Parse(R"({"channel":"trades","data":[]})");
  ASSERT_TRUE(t.r.ok());
  EXPECT_EQ(t.m.trade_count, 0u);
}

TEST(HlParser, UnsupportedChannelsAreReportedNotParsed) {
  EXPECT_EQ(Err(R"({"channel":"pong"})"), ParseError::kUnsupportedChannel);
  EXPECT_EQ(Err(R"({"channel":"subscriptionResponse","data":{"method":"subscribe"}})"),
            ParseError::kUnsupportedChannel);
}

TEST(HlParser, RejectsExcessDecimalsInsteadOfRounding) {
  EXPECT_EQ(Err(Trades(TradeObj("97000.55"))), ParseError::kPrecision);
  // Spelled with an extra zero, it is the same exact price.
  EXPECT_TRUE(Parse(Trades(TradeObj("97000.50"))).r.ok());
  EXPECT_EQ(Err(R"({"channel":"bbo","data":{"coin":"BTC","time":1,"bbo":[null,{"px":"1.0","sz":"0.000001","n":1}]}})"),
            ParseError::kPrecision);
}

TEST(HlParser, ScaleIsAppliedEvenWhenCoinComesLast) {
  // px before coin: the scale is unknown until the object closes.
  const std::string late =
      R"({"channel":"trades","data":[{"px":"190.1234","sz":"2","side":"A","hash":")" + std::string(kHash) +
      R"(","time":1,"tid":2,"users":[")" + std::string(kUser1) + R"(",")" + std::string(kUser2) +
      R"("],"coin":"SOL"}]})";
  const auto p = Parse(late);
  ASSERT_TRUE(p.r.ok()) << to_string(p.r.error);
  EXPECT_EQ(p.m.trades()[0].px, 1901234);
  EXPECT_EQ(p.m.trades()[0].sz, 200u);
  EXPECT_EQ(p.m.trades()[0].side, Side::kAsk);
}

TEST(HlParser, RejectsShapeChanges) {
  // Unknown key (a new field might change the meaning of the others).
  EXPECT_EQ(Err(Trades(TradeObj("1.0", R"(,"liq":true)"))), ParseError::kShape);
  // Missing key.
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"BTC","levels":[[],[]]}})"), ParseError::kShape);
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{}})"), ParseError::kShape);
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"BTC","time":1,"levels":[[{"px":"1","sz":"1"}],[]]}})"),
            ParseError::kShape);
  // Duplicate key.
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"BTC","time":1,"time":2,"levels":[[],[]]}})"),
            ParseError::kShape);
  // Wrong value types.
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"BTC","time":"1","levels":[[],[]]}})"), ParseError::kShape);
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"BTC","time":1.5,"levels":[[],[]]}})"), ParseError::kShape);
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"BTC","time":-1,"levels":[[],[]]}})"), ParseError::kShape);
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"BTC","time":1e3,"levels":[[],[]]}})"), ParseError::kShape);
  EXPECT_EQ(Err(R"({"channel":"bbo","data":{"coin":"BTC","time":1,"bbo":[{"px":1.0,"sz":"1","n":1},null]}})"),
            ParseError::kShape);
  EXPECT_EQ(Err(R"({"channel":"bbo","data":{"coin":"BTC","time":1,"bbo":[{"px":"1e3","sz":"1","n":1},null]}})"),
            ParseError::kShape);
  // Three book sides, one bbo side.
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"BTC","time":1,"levels":[[],[],[]]}})"), ParseError::kShape);
  EXPECT_EQ(Err(R"({"channel":"bbo","data":{"coin":"BTC","time":1,"bbo":[null]}})"), ParseError::kSyntax);
  // Side other than A or B.
  EXPECT_EQ(Err(Trades(std::string(TradeObj()).replace(TradeObj().find("\"B\""), 3, "\"S\""))), ParseError::kShape);
  // Hash and address lengths and digits.
  std::string bad = TradeObj();
  bad.replace(bad.find(kHash), kHash.size(), "0x1234");
  EXPECT_EQ(Err(Trades(bad)), ParseError::kShape);
  bad = TradeObj();
  bad.replace(bad.find(kUser1), 4, "0xzz");
  EXPECT_EQ(Err(Trades(bad)), ParseError::kShape);
  // String escapes are valid JSON but never expected.
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"B\u0054C","time":1,"levels":[[],[]]}})"), ParseError::kShape);
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"B\/C","time":1,"levels":[[],[]]}})"), ParseError::kShape);
  // Envelope: channel must come first; no extra keys.
  EXPECT_EQ(Err(R"({"data":[],"channel":"trades"})"), ParseError::kShape);
  EXPECT_EQ(Err(R"({"channel":"trades","data":[],"x":1})"), ParseError::kShape);
  EXPECT_EQ(Err(R"({"channel":"trades","dat":[]})"), ParseError::kShape);
}

TEST(HlParser, RejectsMalformedJson) {
  for (std::string_view s : {"", "{", "{}", "[]", R"({"channel")", R"({"channel":"trades")",
                             R"({"channel":"trades","data":[)", R"({"channel":"trades","data":[]})"
                             "x",
                             R"({"channel":"trades","data":[]}})", R"({"channel":"trades","data":[],})",
                             R"({"channel":"l2Book","data":{"coin":"BTC","time":01,"levels":[[],[]]}})",
                             R"({"channel":"l2Book","data":{"coin":"BTC","time":1,"levels":[[],[],]}})",
                             R"({"channel":"bbo","data":{"coin":"BTC","time":1,"bbo":[nul,null]}})",
                             "{\"channel\":\"tra\x01\"}"}) {
    const ParseError e = Err(s);
    EXPECT_TRUE(e == ParseError::kSyntax || e == ParseError::kShape) << '"' << s << "\" gave " << to_string(e);
  }
}

TEST(HlParser, RejectsUnknownCoinAndOverflow) {
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"DOGE","time":1,"levels":[[],[]]}})"),
            ParseError::kUnknownCoin);
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"BTC","time":18446744073709551616,"levels":[[],[]]}})"),
            ParseError::kOverflow);
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"BTC","time":1,"levels":[[{"px":"1","sz":"1","n":4294967296}],[]]}})"),
            ParseError::kOverflow);
  // Price above INT64_MAX in units.
  EXPECT_EQ(Err(Trades(TradeObj("922337203685477580.8"))), ParseError::kOverflow);
}

TEST(HlParser, RejectsTooManyLevelsAndTrades) {
  std::string side;
  for (int i = 0; i < 21; ++i) side += std::string(i ? "," : "") + R"({"px":"1","sz":"1","n":1})";
  EXPECT_EQ(Err(R"({"channel":"l2Book","data":{"coin":"BTC","time":1,"levels":[[)" + side + "],[]]}}"),
            ParseError::kTooManyLevels);
  const std::string two = Trades(TradeObj() + "," + TradeObj());
  EXPECT_TRUE(Parse(two, 2).r.ok());
  EXPECT_EQ(Err(two, 1), ParseError::kTooManyTrades);
}

TEST(HlParser, ErrorOffsetPointsAtTheProblem) {
  const std::string s = R"({"channel":"l2Book","data":{"coin":"BTC","time":1,"oops":1,"levels":[[],[]]}})";
  const auto p = Parse(s);
  EXPECT_EQ(p.r.error, ParseError::kShape);
  EXPECT_EQ(s.substr(p.r.offset - 7, 6), "\"oops\"");
}

// Every prefix of a valid frame is rejected (no read past the end, no
// accidental acceptance). ASan turns any overread into a failure.
TEST(HlParser, EveryTruncationIsRejected) {
  const auto frames = lobwire::hl::testing::read_lines(kDir + "/messages.jsonl");
  const CoinTable coins = lobwire::hl::testing::load_coins(kDir + "/coins.txt");
  std::vector<Trade> buf(256);
  Message m;
  m.trade_buf = buf;
  for (std::size_t i = 0; i < 30 && i < frames.size(); ++i) {
    const std::string& f = frames[i];
    for (std::size_t n = 0; n < f.size(); ++n) {
      // Copy so ASan sees the exact end of the buffer.
      const std::vector<char> copy(f.begin(), f.begin() + static_cast<std::ptrdiff_t>(n));
      const ParseResult r = parse_message(std::string_view(copy.data(), copy.size()), coins, m);
      ASSERT_FALSE(r.ok()) << "frame " << i << " prefix " << n;
      ASSERT_NE(m.channel, Channel::kL2Book);
    }
  }
}

}  // namespace
