// Checks the benchmark adapters before any number from them is trusted:
// same usable capacity, FIFO order, and each consume removes one element.

#include "queues.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>

namespace {

template <typename Q>
class AdapterTest : public ::testing::Test {};

constexpr std::size_t kCap = 8;
using Adapters = ::testing::Types<lobwire::bench::LobwireQueue<std::uint64_t, kCap, 64>,
                                  lobwire::bench::LobwireQueue<std::uint64_t, kCap, 128>,
                                  lobwire::bench::LobwirePrivIdxQueue<std::uint64_t, kCap, 64>,
                                  lobwire::bench::LobwirePrivIdxQueue<std::uint64_t, kCap, 128>,
                                  lobwire::bench::RigtorpQueue<std::uint64_t, kCap>,
                                  lobwire::bench::BoostQueue<std::uint64_t, kCap>>;
TYPED_TEST_SUITE(AdapterTest, Adapters);

TYPED_TEST(AdapterTest, SameUsableCapacityAndFifo) {
  auto q = std::make_unique<TypeParam>();
  std::uint64_t pushed = 0;
  while (q->try_push(pushed)) ++pushed;
  EXPECT_EQ(pushed, kCap) << TypeParam::name();
  for (std::uint64_t round = 0; round < 3 * kCap; ++round) {
    std::uint64_t got = ~0ull;
    ASSERT_TRUE(q->try_consume([&](const std::uint64_t& v) { got = v; }));
    EXPECT_EQ(got, round);
    ASSERT_TRUE(q->try_push(pushed++));
  }
  std::uint64_t n = 0;
  while (q->try_consume([](const std::uint64_t&) {})) ++n;
  EXPECT_EQ(n, kCap);
  EXPECT_FALSE(q->try_consume([](const std::uint64_t&) {}));
}

}  // namespace
