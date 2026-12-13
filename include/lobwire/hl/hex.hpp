// Fixed-length hex decoding for Hyperliquid hashes and addresses. Shared by
// lobwire's parser and the simdjson reference so that neither has a faster
// decoder than the other.
//
// Hot path: no allocation, no exceptions, no locks.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace lobwire::hl {

// Value of a hex digit (either case), or 0xFF for any other byte.
inline constexpr std::array<std::uint8_t, 256> kHexValue = [] {
  std::array<std::uint8_t, 256> t{};
  for (auto& v : t) v = 0xFF;
  for (int c = 0; c < 10; ++c) t[static_cast<std::size_t>('0' + c)] = static_cast<std::uint8_t>(c);
  for (int c = 0; c < 6; ++c) {
    t[static_cast<std::size_t>('a' + c)] = static_cast<std::uint8_t>(10 + c);
    t[static_cast<std::size_t>('A' + c)] = static_cast<std::uint8_t>(10 + c);
  }
  return t;
}();

// Decodes exactly 2 * N hex digits starting at p into out. Returns false if
// any byte is not a hex digit; out is then partially written. The caller
// guarantees 2 * N readable bytes.
template <std::size_t N>
constexpr bool decode_hex(const char* p, std::array<std::uint8_t, N>& out) noexcept {
  std::uint8_t bad = 0;
  for (std::size_t i = 0; i < N; ++i) {
    const std::uint8_t hi = kHexValue[static_cast<unsigned char>(p[2 * i])];
    const std::uint8_t lo = kHexValue[static_cast<unsigned char>(p[2 * i + 1])];
    bad |= static_cast<std::uint8_t>(hi | lo);  // 0xFF sets the high bit; digits never do
    out[i] = static_cast<std::uint8_t>((hi << 4) | (lo & 0x0F));
  }
  return (bad & 0x80) == 0;
}

}  // namespace lobwire::hl
