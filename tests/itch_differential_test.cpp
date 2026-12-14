// Differential test: lobwire::itch against bbalouki/itchcpp v1.6.4
// (reference/itch_itchcpp.cpp), an independent implementation of the ITCH
// 5.0 spec.
//
// The synthetic fixtures and the parser come from one reading of the spec,
// so the unit tests cannot catch a misread offset that both repeat. This
// test can: itchcpp must decode every fixture to the same fields.
//
// Then a deterministic mutation sweep over every fixture message (seeded
// byte changes including the type byte, truncations, and extensions)
// requires agreement wherever the two parsers' documented policies agree,
// and the documented difference wherever they do not (itch_itchcpp.hpp).

#include <lobwire/itch/itch.hpp>

#include "itch_itchcpp.hpp"
#include "support/itch_fixtures.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <cstddef>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace lobwire::itch;
using reference::AnyMessage;
namespace fx = lobwire::itch::fixtures;

const std::vector<fx::Bytes>& Messages() {
  static const std::vector<fx::Bytes> m = fx::load_messages(LOBWIRE_FIXTURE_DIR "/itch");
  return m;
}

struct Collect {
  std::vector<AnyMessage> out;
  template <class T>
  void operator()(const T& m) {
    out.emplace_back(m);
  }
};

std::string Describe(const AnyMessage& m) {
  fx::Formatter f;
  std::visit(f, m);
  return f.line;
}

TEST(ItchDifferential, WholeFixtureFileAgrees) {
  const fx::Bytes file = fx::to_binaryfile(Messages(), /*end_marker=*/false);
  Collect lw;
  const ReplayResult r = replay(file, lw);
  ASSERT_TRUE(r.ok()) << to_string(r.error);
  const reference::ItchcppResult ref = reference::parse_itchcpp(file);
  ASSERT_FALSE(ref.truncated);
  EXPECT_EQ(ref.unknown, 0u);
  EXPECT_EQ(ref.malformed, 0u);
  ASSERT_EQ(lw.out.size(), ref.messages.size());
  for (std::size_t i = 0; i < lw.out.size(); ++i) {
    ASSERT_EQ(lw.out[i], ref.messages[i]) << "message " << i << "\n lobwire: " << Describe(lw.out[i])
                                          << "\n itchcpp: " << Describe(ref.messages[i]);
  }
}

fx::Bytes Mutate(const fx::Bytes& msg, std::mt19937_64& rng) {
  fx::Bytes m = msg;
  const int ops = 1 + static_cast<int>(rng() % 3);
  for (int k = 0; k < ops; ++k) {
    switch (rng() % 6) {
      case 0:  // type byte: to another known type or to anything
        m[0] = rng() % 2 ? Messages()[rng() % Messages().size()][0] : static_cast<std::byte>(rng());
        break;
      case 1:  // the side byte of an Add Order, or wherever offset 19 is
        if (m.size() > 19) m[19] = static_cast<std::byte>(rng());
        break;
      case 2:
      case 3:
        m[rng() % m.size()] = static_cast<std::byte>(rng());
        break;
      case 4:  // cut, keeping at least the type byte
        m.resize(1 + rng() % m.size());
        break;
      case 5:  // extend
        m.resize(m.size() + 1 + rng() % 16, static_cast<std::byte>(rng()));
        break;
    }
  }
  return m;
}

// Decodes msg with lobwire, ignoring the side check: the struct itchcpp
// should produce for a message lobwire rejects only for its side.
AnyMessage DecodeAnySide(fx::Bytes msg) {
  const std::byte side = msg[19];
  msg[19] = std::byte{'B'};
  Collect c;
  EXPECT_EQ(decode(msg, c), Error::kOk);
  std::visit(
      [&](auto& m) {
        if constexpr (requires { m.side; }) m.side = static_cast<char>(side);
      },
      c.out.at(0));
  return c.out.at(0);
}

TEST(ItchDifferential, MutantsAgreeWhereThePoliciesAgree) {
  std::mt19937_64 rng(20261214);
  std::size_t n = 0;
  std::size_t accepted = 0;
  std::size_t longer = 0;
  std::size_t bad_side = 0;
  for (int round = 0; round < 64; ++round) {
    for (const fx::Bytes& base : Messages()) {
      const fx::Bytes m = Mutate(base, rng);
      ++n;
      Collect lw;
      const Error e = decode(m, lw);
      const reference::ItchcppResult ref = reference::parse_itchcpp(fx::to_binaryfile({m}, false));
      ASSERT_FALSE(ref.truncated);
      const std::size_t want = kMessageLength[static_cast<unsigned char>(m[0])];
      switch (e) {
        case Error::kOk:
          ++accepted;
          ASSERT_EQ(ref.messages.size(), 1u) << Describe(lw.out.at(0));
          ASSERT_EQ(ref.messages[0], lw.out.at(0))
              << "\n lobwire: " << Describe(lw.out[0]) << "\n itchcpp: " << Describe(ref.messages[0]);
          break;
        case Error::kUnknownType:
          ASSERT_EQ(ref.messages.size(), 0u);
          ASSERT_EQ(ref.unknown, 1u);
          break;
        case Error::kLengthMismatch:
          if (m.size() < want) {
            ASSERT_EQ(ref.messages.size(), 0u);
            ASSERT_EQ(ref.malformed, 1u);
          } else {
            // Documented difference: itchcpp decodes the first `want` bytes.
            ++longer;
            const fx::Bytes head(m.begin(), m.begin() + static_cast<std::ptrdiff_t>(want));
            Collect h;
            const Error he = decode(head, h);
            ASSERT_EQ(ref.messages.size(), 1u);
            if (he == Error::kOk) {
              ASSERT_EQ(ref.messages[0], h.out.at(0));
            } else {
              ASSERT_EQ(he, Error::kBadSide);
              ASSERT_EQ(ref.messages[0], DecodeAnySide(head));
            }
          }
          break;
        case Error::kBadSide:
          // Documented difference: itchcpp does not check the side.
          ++bad_side;
          ASSERT_EQ(ref.messages.size(), 1u);
          ASSERT_EQ(ref.messages[0], DecodeAnySide(m));
          break;
        default:
          FAIL() << "unexpected " << to_string(e);
      }
    }
  }
  // The sweep must exercise every branch, or it proves less than it claims.
  EXPECT_GT(accepted, n / 10);
  EXPECT_GT(longer, 1000u);
  EXPECT_GT(bad_side, 100u);
  std::printf("mutants %zu: accepted %zu, longer %zu, bad side %zu\n", n, accepted, longer, bad_side);
}

}  // namespace
