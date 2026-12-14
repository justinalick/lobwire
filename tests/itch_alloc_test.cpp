// Hot-path allocation test for the ITCH 5.0 decoder and replay loop:
// replaying every committed fixture message, and rejecting malformed input,
// calls operator new zero times.

#include <lobwire/itch/itch.hpp>

#include "support/counting_new.hpp"
#include "support/itch_fixtures.hpp"

#include <gtest/gtest.h>

#include <cstdint>

namespace {

using namespace lobwire::itch;
namespace fx = lobwire::itch::fixtures;

struct Sum {
  std::uint64_t acc = 0;
  template <class T>
  void operator()(const T& m) noexcept {
    acc += m.c.timestamp;
  }
};

TEST(ItchAlloc, ReplayAllocatesNothing) {
  const auto msgs = fx::load_messages(LOBWIRE_FIXTURE_DIR "/itch");
  const fx::Bytes good = fx::to_binaryfile(msgs);
  fx::Bytes bad = good;
  bad[2 + msgs[0].size() + 2] = std::byte{0xfe};  // second message: unknown type
  bad.resize(bad.size() - 5);                          // and a truncated tail
  Sum s;

  const std::uint64_t before = lobwire::testing::allocation_count();
  const ReplayResult a = replay(good, s);
  const ReplayResult b = replay(bad, s);
  const Error c = decode(std::span(good).subspan(2, 3), s);
  const std::uint64_t after = lobwire::testing::allocation_count();

  EXPECT_EQ(after - before, 0u);
  EXPECT_TRUE(a.ok());
  EXPECT_EQ(a.messages, msgs.size());
  EXPECT_EQ(b.error, Error::kTruncated);
  EXPECT_EQ(b.unknown, 1u);
  EXPECT_EQ(c, Error::kLengthMismatch);
  EXPECT_NE(s.acc, 0u);
}

}  // namespace
