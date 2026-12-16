// libFuzzer target for lobwire::itch::Book (include/lobwire/itch/book.hpp).
//
// The input is an operation stream, 8 bytes per operation, applied to the
// book and to the slow reference model (tests/support/itch_book_model.hpp):
//
//   byte 0      operation: add, add with MPID, execute, execute with price,
//               cancel, delete, replace (mod 7)
//   byte 1      locate (mod 4), so operations collide on a few books
//   byte 2      order reference (mod 48), so duplicates and misses are common
//   byte 3      side: 'B', 'S', or (rarely) an invalid byte
//   bytes 4-5   shares or reduction, big-endian
//   byte 6      price tick (mod 16)
//   byte 7      replace's new reference (mod 48)
//
// The first byte of the input picks small pool sizes so both pool-full errors
// are reachable. Checks, under ASan+UBSan: every operation returns the same
// error from both; at the end the full state matches and the structural
// checks hold (levels ordered, totals and counts consistent, order lookup
// agrees with the level walk, live counts add up).
//
// No seed corpus: any byte string is a valid operation stream.

#include <lobwire/itch/book.hpp>

#include "support/itch_book_model.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace {

using namespace lobwire::itch;
using lobwire::itch::testing::BookModel;

[[noreturn]] void fail(const char* what, std::size_t op) {
  std::fprintf(stderr, "itch_book_fuzz: %s at operation %zu\n", what, op);
  std::abort();
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  if (size < 1) return 0;
  const BookCapacity cap{4u + data[0] % 61u, 2u + (data[0] >> 4) % 15u};
  Book book(cap);
  BookModel model(cap);
  ++data;
  --size;

  for (std::size_t op = 0; op * 8 + 8 <= size; ++op) {
    const std::uint8_t* p = data + op * 8;
    const Common c{static_cast<std::uint16_t>(p[1] % 4u), 0, 0};
    const std::uint64_t ref = p[2] % 48u;
    const char side = p[3] < 120 ? 'B' : (p[3] < 250 ? 'S' : static_cast<char>(p[3]));
    const auto n = static_cast<std::uint32_t>((p[4] << 8) | p[5]);
    const auto px = static_cast<Price4>(1000u + 100u * (p[6] % 16u));
    const std::uint64_t new_ref = p[7] % 48u;

    BookError got{};
    BookError want{};
    auto both = [&](const auto& msg) {
      got = book.apply(msg);
      want = model.apply(msg);
    };
    switch (p[0] % 7u) {
      case 0:
        both(AddOrder{c, ref, side, n, Symbol{}, px});
        break;
      case 1:
        both(AddOrderMpid{c, ref, side, n, Symbol{}, px, Mpid{}});
        break;
      case 2:
        both(OrderExecuted{c, ref, n, 0});
        break;
      case 3:
        both(OrderExecutedWithPrice{c, ref, n, 0, 'Y', px});
        break;
      case 4:
        both(OrderCancel{c, ref, n});
        break;
      case 5:
        both(OrderDelete{c, ref});
        break;
      default:
        both(OrderReplace{c, ref, new_ref, n, px});
        break;
    }
    if (got != want) fail("book and model returned different errors", op);
  }

  for (const auto& [loc, side] : model.touched()) {
    if (lobwire::itch::testing::rows(book, loc, side) != model.rows(loc, side)) fail("state differs", size / 8);
  }
  if (book.live_orders() != model.live_orders() || book.live_levels() != model.live_levels()) {
    fail("live counts differ", size / 8);
  }
  if (!lobwire::itch::testing::check_book(book, model.touched(), true).empty()) fail("structural check", size / 8);
  return 0;
}
