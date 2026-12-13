// Exact decimal parsing (include/lobwire/hl/decimal.hpp).

#include <lobwire/hl/decimal.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <string_view>

namespace {

using lobwire::hl::DecimalError;
using lobwire::hl::parse_decimal;

DecimalError Parse(std::string_view s, unsigned dec, std::uint64_t& out,
                   std::uint64_t max = UINT64_MAX) {
  return parse_decimal(s, dec, max, out);
}

TEST(HlDecimal, ParsesExactly) {
  std::uint64_t v = 0;
  EXPECT_EQ(Parse("97105.0", 1, v), DecimalError::kOk);
  EXPECT_EQ(v, 971050u);
  EXPECT_EQ(Parse("97105", 1, v), DecimalError::kOk);
  EXPECT_EQ(v, 971050u);
  EXPECT_EQ(Parse("0.00031", 5, v), DecimalError::kOk);
  EXPECT_EQ(v, 31u);
  EXPECT_EQ(Parse("0", 5, v), DecimalError::kOk);
  EXPECT_EQ(v, 0u);
  EXPECT_EQ(Parse("0.018502", 6, v), DecimalError::kOk);
  EXPECT_EQ(v, 18502u);
  EXPECT_EQ(Parse("12", 0, v), DecimalError::kOk);
  EXPECT_EQ(v, 12u);
}

TEST(HlDecimal, TrailingZerosPastTheScaleAreNotSignificant) {
  std::uint64_t v = 0;
  EXPECT_EQ(Parse("100.000", 1, v), DecimalError::kOk);
  EXPECT_EQ(v, 1000u);
  EXPECT_EQ(Parse("120.0", 0, v), DecimalError::kOk);
  EXPECT_EQ(v, 120u);
  EXPECT_EQ(Parse("1.2300", 2, v), DecimalError::kOk);
  EXPECT_EQ(v, 123u);
}

TEST(HlDecimal, ExcessDecimalsAreRejectedNotRounded) {
  std::uint64_t v = 42;
  EXPECT_EQ(Parse("97105.05", 1, v), DecimalError::kPrecision);
  EXPECT_EQ(Parse("0.000001", 5, v), DecimalError::kPrecision);
  EXPECT_EQ(Parse("1.5", 0, v), DecimalError::kPrecision);
  EXPECT_EQ(v, 42u) << "output must be untouched on error";
}

TEST(HlDecimal, RejectsNonDecimals) {
  std::uint64_t v = 0;
  for (std::string_view s : {"", ".5", "1.", "-1", "+1", "1e3", "1.2.3", " 1", "1 ", "0x10", "1,5",
                             "NaN", "inf", "."}) {
    EXPECT_EQ(Parse(s, 6, v), DecimalError::kSyntax) << '"' << s << '"';
  }
}

TEST(HlDecimal, Overflow) {
  std::uint64_t v = 0;
  EXPECT_EQ(Parse("18446744073709551615", 0, v), DecimalError::kOk);
  EXPECT_EQ(v, UINT64_MAX);
  EXPECT_EQ(Parse("18446744073709551616", 0, v), DecimalError::kOverflow);
  // Fits as digits, overflows once scaled.
  EXPECT_EQ(Parse("18446744073709551615", 1, v), DecimalError::kOverflow);
  // Prices are capped at INT64_MAX by the caller.
  EXPECT_EQ(Parse("9223372036854775807", 0, v, INT64_MAX), DecimalError::kOk);
  EXPECT_EQ(Parse("9223372036854775808", 0, v, INT64_MAX), DecimalError::kOverflow);
  // Many leading zeros are not an overflow.
  EXPECT_EQ(Parse("000000000000000000000000001.5", 1, v), DecimalError::kOk);
  EXPECT_EQ(v, 15u);
}

TEST(HlDecimal, ScaleLimits) {
  std::uint64_t v = 0;
  EXPECT_EQ(Parse("1", 9, v), DecimalError::kPrecision);
  lobwire::hl::Scale s;
  ASSERT_TRUE(lobwire::hl::perp_scale(5, s));
  EXPECT_EQ(s, (lobwire::hl::Scale{1, 5}));
  ASSERT_TRUE(lobwire::hl::spot_scale(2, s));
  EXPECT_EQ(s, (lobwire::hl::Scale{6, 2}));
  EXPECT_FALSE(lobwire::hl::perp_scale(7, s));
  EXPECT_FALSE(lobwire::hl::spot_scale(9, s));
}

// Usable at compile time.
static_assert([] {
  std::uint64_t v = 0;
  return parse_decimal("1.25", 2, UINT64_MAX, v) == DecimalError::kOk && v == 125;
}());

}  // namespace
