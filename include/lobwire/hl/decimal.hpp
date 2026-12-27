// Exact decimal string to fixed-point conversion for Hyperliquid prices and
// sizes.
//
// Hyperliquid sends prices and sizes as decimal strings. Per the "Tick and lot
// size" page of the Hyperliquid docs (verified 2026-12-13), a size has at most
// szDecimals decimals and a price at most MAX_DECIMALS - szDecimals decimals,
// where MAX_DECIMALS is 6 for perps and 8 for spot. Every valid value is
// therefore an exact integer in units of 10^-decimals, and lobwire stores it
// that way. No float touches a price.
//
// Rule (borrowed from justinalick/hyperghost): a value with more significant
// decimals than the scale allows is rejected, never rounded. Trailing zeros
// past the scale are not significant and are accepted ("100.00" at one price
// decimal is 1000). Rounding would silently change a price that the exchange
// never quoted; a rejection surfaces a wrong scale table or a feed change.
//
// Hot path: no allocation, no exceptions, no locks.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace lobwire::hl {

enum class DecimalError : std::uint8_t {
  kOk = 0,
  kSyntax,     // not [0-9]+ or [0-9]+.[0-9]+
  kPrecision,  // more significant decimals than the scale allows
  kOverflow,   // does not fit in the target integer
};

// Maximum decimals any Hyperliquid scale can need (spot prices with
// szDecimals 0). Larger scales are rejected so that 10^decimals cannot
// overflow.
inline constexpr unsigned kMaxScaleDecimals = 8;

// Parses s into an unsigned integer in units of 10^-decimals. Accepts only
// plain non-negative decimals: one or more digits, optionally followed by a
// '.' and one or more digits. No sign, exponent, or whitespace. Leading zeros
// are accepted ("0.5", and also "00.5", which Hyperliquid never sends but is
// still an exact decimal).
//
// Values above max_value are kOverflow. Callers pass INT64_MAX for prices so
// the result fits a signed 64-bit price.
constexpr DecimalError parse_decimal(std::string_view s, unsigned decimals, std::uint64_t max_value,
                                     std::uint64_t& out) noexcept {
  if (decimals > kMaxScaleDecimals) return DecimalError::kPrecision;
  const char* p = s.data();
  const char* const end = p + s.size();

  const char* const int_begin = p;
  while (p != end && static_cast<unsigned char>(*p - '0') <= 9) ++p;
  const char* const int_end = p;
  if (int_end == int_begin) return DecimalError::kSyntax;

  const char* frac_begin = end;
  const char* frac_end = end;
  if (p != end) {
    if (*p != '.') return DecimalError::kSyntax;
    ++p;
    frac_begin = p;
    while (p != end && static_cast<unsigned char>(*p - '0') <= 9) ++p;
    if (p != end || p == frac_begin) return DecimalError::kSyntax;
    frac_end = p;
    // Trailing zeros are not significant.
    while (frac_end != frac_begin && frac_end[-1] == '0') --frac_end;
  }
  const auto frac_len = static_cast<std::size_t>(frac_end - frac_begin);
  if (frac_len > decimals) return DecimalError::kPrecision;

  // Accumulate with an overflow check per digit. 19 or fewer digits always
  // fit in uint64, but the check is one compare and keeps the code simple.
  std::uint64_t v = 0;
  constexpr std::uint64_t kLimit = UINT64_MAX / 10;
  auto push = [&](char c) noexcept -> bool {
    const auto d = static_cast<std::uint64_t>(c - '0');
    if (v > kLimit || (v == kLimit && d > UINT64_MAX % 10)) return false;
    v = v * 10 + d;
    return true;
  };
  for (const char* q = int_begin; q != int_end; ++q) {
    if (!push(*q)) return DecimalError::kOverflow;
  }
  for (const char* q = frac_begin; q != frac_end; ++q) {
    if (!push(*q)) return DecimalError::kOverflow;
  }
  for (std::size_t i = frac_len; i < decimals; ++i) {
    if (!push('0')) return DecimalError::kOverflow;
  }
  if (v > max_value) return DecimalError::kOverflow;
  out = v;
  return DecimalError::kOk;
}

// Per-coin scale. px_decimals and sz_decimals are the units of the stored
// integers: a price p means p * 10^-px_decimals.
struct Scale {
  std::uint8_t px_decimals = 0;
  std::uint8_t sz_decimals = 0;

  friend constexpr bool operator==(Scale, Scale) noexcept = default;
};

// Perp scale from the coin's szDecimals (meta endpoint): prices have at most
// 6 - szDecimals decimals. Returns false if szDecimals > 6.
constexpr bool perp_scale(unsigned sz_decimals, Scale& out) noexcept {
  if (sz_decimals > 6) return false;
  out = Scale{static_cast<std::uint8_t>(6 - sz_decimals), static_cast<std::uint8_t>(sz_decimals)};
  return true;
}

// Spot scale: prices have at most 8 - szDecimals decimals.
constexpr bool spot_scale(unsigned sz_decimals, Scale& out) noexcept {
  if (sz_decimals > 8) return false;
  out = Scale{static_cast<std::uint8_t>(8 - sz_decimals), static_cast<std::uint8_t>(sz_decimals)};
  return true;
}

}  // namespace lobwire::hl
