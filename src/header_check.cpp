// Built with -Wconversion -Wsign-conversion (lobwire_strict). Includes every
// public header and instantiates the header-only ring's whole API for a
// trivial, a non-trivial, and a large element type at both paddings, so
// template code is checked too. Not linked into anything.

#include <lobwire/binance/sbe.hpp>
#include <lobwire/hl/decimal.hpp>
#include <lobwire/hl/hex.hpp>
#include <lobwire/hl/messages.hpp>
#include <lobwire/spsc_ring.hpp>
#include <lobwire/version.hpp>

#include <array>
#include <cstdint>
#include <string>

namespace lobwire::detail_header_check {

template <typename T, std::size_t Cap, std::size_t Pad>
[[maybe_unused]] std::size_t exercise(T v) {
  static SpscRing<T, Cap, Pad> r;
  bool ok = r.try_push(v);
  ok = r.try_emplace(v) && ok;
  if (T* p = r.front()) {
    (void)p;
    r.pop();
  }
  T out{};
  ok = r.try_pop(out) && ok;
  return r.size_approx() + (r.empty() ? 1u : 0u) + r.capacity() + (ok ? 1u : 0u);
}

template std::size_t exercise<std::uint64_t, 1024, 64>(std::uint64_t);
template std::size_t exercise<std::uint64_t, 1024, 128>(std::uint64_t);
template std::size_t exercise<std::string, 2, 64>(std::string);
template std::size_t exercise<std::array<std::uint64_t, 32>, 64, 128>(std::array<std::uint64_t, 32>);

}  // namespace lobwire::detail_header_check
