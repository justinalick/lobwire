// Differential test: lobwire's specialized parser and the simdjson On Demand
// reference (reference/hl_simdjson.cpp) accept every fixture frame and
// produce identical structs. Both enforce the same contract, so any
// difference is a bug in one of them.

#include <lobwire/hl/messages.hpp>

#include "hl_simdjson.hpp"
#include "support/hl_fixtures.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using namespace lobwire::hl;

bool SameMessage(const Message& a, const Message& b) {
  if (a.channel != b.channel) return false;
  switch (a.channel) {
    case Channel::kL2Book: return a.book == b.book;
    case Channel::kBbo: return a.bbo == b.bbo;
    case Channel::kTrades: {
      if (a.trade_count != b.trade_count) return false;
      for (std::size_t i = 0; i < a.trade_count; ++i) {
        if (!(a.trades()[i] == b.trades()[i])) return false;
      }
      return true;
    }
    case Channel::kNone: return true;
  }
  return false;
}

struct Both {
  std::vector<Trade> buf_a = std::vector<Trade>(256);
  std::vector<Trade> buf_b = std::vector<Trade>(256);
  Message a, b;
  reference::SimdjsonParser ref;
  Both() {
    a.trade_buf = buf_a;
    b.trade_buf = buf_b;
  }
  // Returns {lobwire result, simdjson result}.
  std::pair<ParseError, ParseError> Run(const std::string& frame, const CoinTable& coins) {
    const ParseError ea = parse_message(frame, coins, a).error;
    const simdjson::padded_string padded(frame);
    const ParseError eb = ref.parse(padded, coins, b);
    return {ea, eb};
  }
};

TEST(HlDifferential, FixturesParseIdentically) {
  const std::string dir = LOBWIRE_FIXTURE_DIR "/hyperliquid";
  const CoinTable coins = lobwire::hl::testing::load_coins(dir + "/coins.txt");
  const auto frames = lobwire::hl::testing::read_lines(dir + "/messages.jsonl");
  Both p;
  for (std::size_t i = 0; i < frames.size(); ++i) {
    const auto [ea, eb] = p.Run(frames[i], coins);
    ASSERT_EQ(ea, ParseError::kOk) << "lobwire, frame " << i;
    ASSERT_EQ(eb, ParseError::kOk) << "simdjson, frame " << i << ": " << to_string(eb);
    ASSERT_TRUE(SameMessage(p.a, p.b)) << "frame " << i;
  }
}

// Each rejection rule is enforced by both parsers.
TEST(HlDifferential, BothRejectShapeViolations) {
  CoinTable coins;
  Scale s;
  perp_scale(5, s);
  coins.add("BTC", s);
  Both p;
  for (std::string frame : {
           R"({"channel":"l2Book","data":{"coin":"BTC","time":1,"oops":1,"levels":[[],[]]}})",
           R"({"channel":"l2Book","data":{"coin":"BTC","levels":[[],[]]}})",
           R"({"channel":"l2Book","data":{"coin":"BTC","time":1,"time":2,"levels":[[],[]]}})",
           R"({"channel":"l2Book","data":{"coin":"BTC","time":1.5,"levels":[[],[]]}})",
           R"({"channel":"l2Book","data":{"coin":"BTC","time":1,"levels":[[],[],[]]}})",
           R"({"channel":"l2Book","data":{"coin":"ETH","time":1,"levels":[[],[]]}})",
           R"({"channel":"l2Book","data":{"coin":"BTC","time":1,"levels":[[{"px":"1.05","sz":"1","n":1}],[]]}})",
           R"({"channel":"bbo","data":{"coin":"BTC","time":1,"bbo":[null]}})",
           R"({"data":[],"channel":"trades"})",
           R"({"channel":"trades","data":[],"x":1})",
           R"({"channel":"trades","data":[]} x)",
           R"({"channel":"trades","data":[{"coin":"BTC"}]})",
       }) {
    const auto [ea, eb] = p.Run(frame, coins);
    EXPECT_NE(ea, ParseError::kOk) << frame;
    EXPECT_NE(eb, ParseError::kOk) << frame;
  }
}

}  // namespace
