// Hot-path allocation test for the Binance SBE decoder: decoding every
// committed fixture frame, valid or rejected, calls operator new zero times.

#include <lobwire/binance/sbe.hpp>

#include "support/binance_fixtures.hpp"
#include "support/counting_new.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using namespace lobwire::binance;

TEST(BinanceSbeAlloc, DecodingAllocatesNothing) {
  auto frames = fixtures::load_frames(LOBWIRE_FIXTURE_DIR "/binance/frames.hex");
  // Rejected inputs too: errors must not allocate either.
  const std::size_t valid = frames.size();
  frames.push_back({});
  frames.push_back(fixtures::Frame(frames.front().begin(), frames.front().begin() + 12));
  fixtures::Frame trailing = frames.front();
  trailing.push_back(std::byte{0});
  frames.push_back(trailing);
  fixtures::Output out;

  std::size_t ok = 0;
  const std::uint64_t before = lobwire::testing::allocation_count();
  for (const fixtures::Frame& f : frames) {
    ok += decode(f, out.msg).ok() ? 1 : 0;
  }
  const std::uint64_t after = lobwire::testing::allocation_count();
  EXPECT_EQ(after - before, 0u);
  EXPECT_EQ(ok, valid);
}

}  // namespace
