// Fixed-length hex decoding (include/lobwire/hl/hex.hpp).

#include <lobwire/hl/hex.hpp>

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>

namespace {

using lobwire::hl::decode_hex;

TEST(HlHex, DecodesBothCases) {
  std::array<std::uint8_t, 4> out{};
  ASSERT_TRUE(decode_hex("00aBcDfF", out));
  EXPECT_EQ(out, (std::array<std::uint8_t, 4>{0x00, 0xab, 0xcd, 0xff}));
}

TEST(HlHex, RejectsEveryNonHexByteInEveryPosition) {
  for (int c = 0; c < 256; ++c) {
    const bool is_hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    for (std::size_t pos = 0; pos < 4; ++pos) {
      std::string s = "1234";
      s[pos] = static_cast<char>(c);
      std::array<std::uint8_t, 2> out{};
      EXPECT_EQ(decode_hex(s.data(), out), is_hex) << "byte " << c << " at " << pos;
    }
  }
}

static_assert([] {
  std::array<std::uint8_t, 1> out{};
  return decode_hex("7f", out) && out[0] == 0x7f && !decode_hex("g0", out);
}());

}  // namespace
