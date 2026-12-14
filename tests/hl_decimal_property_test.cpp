// Property test: parse_decimal against an independent reference.
//
// The HL differential test and fuzzer compare lobwire's parser with a
// simdjson-based reference, but both sides call the same parse_decimal, so
// they cannot see a bug in the string-to-price conversion itself. This test
// checks parse_decimal against a reference written a different way: it
// builds the scaled value as a digit string and decides overflow by
// comparing that string with max_value's decimal digits, then converts with
// std::from_chars. It shares no code with decimal.hpp.
//
// Inputs: random strings over digits, '.', and a few junk bytes; random
// well-formed decimals; and every value at and around the UINT64_MAX and
// INT64_MAX boundaries at every scale from 0 to 8 (plus 9, which must be
// rejected). Seeded, so a failure reproduces.

#include <lobwire/hl/decimal.hpp>

#include <gtest/gtest.h>

#include <charconv>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

using lobwire::hl::DecimalError;
using lobwire::hl::kMaxScaleDecimals;
using lobwire::hl::parse_decimal;

constexpr std::uint64_t kInt64Max = 9'223'372'036'854'775'807ull;

bool all_digits(std::string_view s) {
  if (s.empty()) return false;
  for (char c : s)
    if (c < '0' || c > '9') return false;
  return true;
}

// Reference. Error precedence follows the contract in decimal.hpp: scale too
// large, then syntax, then precision, then overflow.
DecimalError reference(std::string_view s, unsigned decimals, std::uint64_t max_value,
                       std::uint64_t& out) {
  if (decimals > kMaxScaleDecimals) return DecimalError::kPrecision;
  const auto dot = s.find('.');
  const std::string_view ip = s.substr(0, dot);
  std::string_view fp;
  if (dot != std::string_view::npos) {
    fp = s.substr(dot + 1);
    if (!all_digits(fp)) return DecimalError::kSyntax;
  }
  if (!all_digits(ip)) return DecimalError::kSyntax;
  std::string frac{fp};
  while (!frac.empty() && frac.back() == '0') frac.pop_back();
  if (frac.size() > decimals) return DecimalError::kPrecision;
  std::string digits = std::string{ip} + frac + std::string(decimals - frac.size(), '0');
  const auto nz = digits.find_first_not_of('0');
  digits = nz == std::string::npos ? "0" : digits.substr(nz);
  const std::string limit = std::to_string(max_value);
  if (digits.size() > limit.size() || (digits.size() == limit.size() && digits > limit))
    return DecimalError::kOverflow;
  std::uint64_t v = 0;
  const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), v);
  if (r.ec != std::errc{} || r.ptr != digits.data() + digits.size()) {
    ADD_FAILURE() << "reference conversion failed for " << digits;
    return DecimalError::kSyntax;
  }
  out = v;
  return DecimalError::kOk;
}

void check(std::string_view s, unsigned decimals, std::uint64_t max_value) {
  std::uint64_t got = 0xdeadbeef;
  std::uint64_t want = 0xdeadbeef;
  const DecimalError eg = parse_decimal(s, decimals, max_value, got);
  const DecimalError ew = reference(s, decimals, max_value, want);
  ASSERT_EQ(static_cast<int>(eg), static_cast<int>(ew))
      << "input \"" << s << "\" decimals " << decimals << " max " << max_value;
  if (eg == DecimalError::kOk) {
    ASSERT_EQ(got, want) << "input \"" << s << "\" decimals " << decimals;
  } else {
    ASSERT_EQ(got, 0xdeadbeefu) << "out written on error, input \"" << s << "\"";
  }
}

// Places a decimal point so that `digits` read at `decimals` scale is the
// integer `digits`, optionally with trailing zeros appended to the fraction.
std::string at_scale(const std::string& digits, unsigned decimals, unsigned extra_zeros) {
  std::string d = digits;
  if (d.size() <= decimals) d = std::string(decimals - d.size() + 1, '0') + d;
  std::string s = d.substr(0, d.size() - decimals);
  if (decimals > 0 || extra_zeros > 0) {
    s += '.';
    s += d.substr(d.size() - decimals);
    s += std::string(extra_zeros, '0');
  }
  return s;
}

TEST(HlDecimalProperty, BoundariesAtEveryScale) {
  std::vector<std::string> values;
  for (std::uint64_t base : {UINT64_MAX, kInt64Max}) {
    for (std::uint64_t delta : {0ull, 1ull, 9ull, 10ull}) {
      values.push_back(std::to_string(base - delta));
    }
  }
  values.push_back("18446744073709551616");  // UINT64_MAX + 1
  values.push_back("18446744073709551620");
  values.push_back("9223372036854775808");  // INT64_MAX + 1
  values.push_back("99999999999999999999");
  values.push_back("100000000000000000000");
  values.push_back("0");
  values.push_back("1");
  for (const auto& v : values) {
    for (unsigned dec = 0; dec <= kMaxScaleDecimals + 1; ++dec) {
      for (unsigned zeros : {0u, 1u, 3u}) {
        const std::string s = at_scale(v, dec, zeros);
        for (std::uint64_t max : {UINT64_MAX, kInt64Max}) {
          check(s, dec, max);
          // The same digits one decimal place off in each direction.
          if (dec > 0) check(s, dec - 1, max);
          check(s, dec + 1 <= kMaxScaleDecimals + 1 ? dec + 1 : dec, max);
        }
      }
    }
  }
}

TEST(HlDecimalProperty, RandomWellFormedDecimals) {
  std::mt19937_64 rng(20261214);
  std::uniform_int_distribution<int> digit(0, 9);
  std::uniform_int_distribution<int> int_len(1, 21);
  std::uniform_int_distribution<int> frac_len(0, 12);
  std::uniform_int_distribution<unsigned> scale(0, kMaxScaleDecimals);
  for (int i = 0; i < 300'000; ++i) {
    std::string s;
    const int il = int_len(rng);
    for (int k = 0; k < il; ++k) s += static_cast<char>('0' + digit(rng));
    const int fl = frac_len(rng);
    if (fl > 0) {
      s += '.';
      for (int k = 0; k < fl; ++k) s += static_cast<char>('0' + (rng() % 3 == 0 ? 0 : digit(rng)));
    }
    const std::uint64_t max = (rng() & 1) ? UINT64_MAX : kInt64Max;
    check(s, scale(rng), max);
  }
}

TEST(HlDecimalProperty, RandomStrings) {
  std::mt19937_64 rng(42);
  using namespace std::string_view_literals;
  // The sv literal keeps the embedded NUL byte.
  constexpr std::string_view kAlphabet = "0123456789012345678900000..-+eE x\0"sv;
  std::uniform_int_distribution<std::size_t> pick(0, kAlphabet.size() - 1);
  std::uniform_int_distribution<int> len(0, 24);
  std::uniform_int_distribution<unsigned> scale(0, kMaxScaleDecimals + 1);
  for (int i = 0; i < 300'000; ++i) {
    std::string s;
    const int n = len(rng);
    for (int k = 0; k < n; ++k) s += kAlphabet[pick(rng)];
    check(s, scale(rng), (rng() & 1) ? UINT64_MAX : kInt64Max);
  }
}

}  // namespace
