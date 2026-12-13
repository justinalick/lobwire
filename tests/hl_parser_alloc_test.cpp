// Hot-path allocation test for the Hyperliquid parser: parsing every
// committed fixture frame, valid or rejected, calls operator new zero times.

#include <lobwire/hl/messages.hpp>

#include "support/counting_new.hpp"
#include "support/hl_fixtures.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

TEST(HlParserAlloc, ParsingAllocatesNothing) {
  const std::string dir = LOBWIRE_FIXTURE_DIR "/hyperliquid";
  const auto coins = lobwire::hl::testing::load_coins(dir + "/coins.txt");
  auto frames = lobwire::hl::testing::read_lines(dir + "/messages.jsonl");
  // Rejected inputs too: errors must not allocate either.
  frames.push_back(R"({"channel":"pong"})");
  frames.push_back(R"({"channel":"l2Book","data":{"coin":"NOPE","time":1,"levels":[[],[]]}})");
  frames.push_back(frames.front().substr(0, frames.front().size() / 2));
  std::vector<lobwire::hl::Trade> buf(256);
  lobwire::hl::Message m;
  m.trade_buf = buf;

  std::size_t ok = 0;
  const std::uint64_t before = lobwire::testing::allocation_count();
  for (const std::string& f : frames) {
    ok += lobwire::hl::parse_message(f, coins, m).ok() ? 1 : 0;
  }
  const std::uint64_t after = lobwire::testing::allocation_count();
  EXPECT_EQ(after - before, 0u);
  EXPECT_EQ(ok, frames.size() - 3);
}

}  // namespace
