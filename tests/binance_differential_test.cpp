// Differential test: lobwire::binance::decode against the sbe-tool generated
// reference (reference/binance_sbetool.cpp).
//
// On every committed fixture both must accept and produce the same Message.
// Then a deterministic mutation sweep (seeded byte flips, truncations, and
// insertions on every fixture) requires the two to agree on acceptance in
// both directions and, when both accept, on every field. Error codes may
// differ: the two check rules in different orders.

#include <lobwire/binance/sbe.hpp>

#include "binance_sbetool.hpp"
#include "support/binance_fixtures.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace lobwire::binance;
using fixtures::Frame;
using fixtures::Output;

const std::vector<Frame>& Frames() {
  static const std::vector<Frame> f = fixtures::load_frames(LOBWIRE_FIXTURE_DIR "/binance/frames.hex");
  return f;
}

TEST(BinanceDifferential, FixturesAgree) {
  Output a;
  Output b;
  for (std::size_t i = 0; i < Frames().size(); ++i) {
    const DecodeResult r = decode(Frames()[i], a.msg);
    const DecodeError e = reference::decode_sbetool(Frames()[i], b.msg);
    ASSERT_TRUE(r.ok()) << "frame " << i;
    ASSERT_EQ(e, DecodeError::kOk) << "frame " << i << ": " << to_string(e);
    EXPECT_TRUE(same_message(a.msg, b.msg)) << "frame " << i;
  }
}

// Mutates a copy of f: flip bytes, cut, or insert, chosen by rng.
Frame Mutate(const Frame& f, std::mt19937_64& rng) {
  Frame m = f;
  const int ops = 1 + static_cast<int>(rng() % 3);
  for (int k = 0; k < ops; ++k) {
    const std::size_t at = m.empty() ? 0 : rng() % m.size();
    switch (rng() % 5) {
      case 0:
      case 1:  // biased to the header and root, where most rules live
        if (!m.empty()) m[rng() % std::min<std::size_t>(m.size(), 40)] = static_cast<std::byte>(rng());
        break;
      case 2:
        if (!m.empty()) m[at] = static_cast<std::byte>(rng());
        break;
      case 3: m.resize(at); break;
      case 4: m.insert(m.begin() + static_cast<std::ptrdiff_t>(at), static_cast<std::byte>(rng())); break;
    }
  }
  return m;
}

TEST(BinanceDifferential, MutationsAgreeOnAcceptanceAndOutput) {
  std::mt19937_64 rng(20261214);
  Output a;
  Output b;
  std::size_t accepted = 0;
  std::size_t total = 0;
  for (const Frame& f : Frames()) {
    for (int n = 0; n < 200; ++n) {
      // Exact-size heap copy so ASan sees any read past the end.
      const Frame m = Mutate(f, rng);
      const bool ra = decode(m, a.msg).ok();
      const bool rb = reference::decode_sbetool(m, b.msg) == DecodeError::kOk;
      ++total;
      ASSERT_EQ(ra, rb) << "mutant of " << f.size() << " bytes, now " << m.size();
      if (ra) {
        ++accepted;
        ASSERT_TRUE(same_message(a.msg, b.msg));
      }
    }
  }
  std::printf("mutants: %zu, accepted by both: %zu\n", total, accepted);
  // Both outcomes must be exercised, or the sweep proves nothing.
  EXPECT_GT(accepted, total / 50);
  EXPECT_LT(accepted, total - total / 50);
}

}  // namespace
