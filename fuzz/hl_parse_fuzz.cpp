// libFuzzer target for lobwire::hl::parse_message.
//
// Checks, for every input:
//   1. No crash, overread, or undefined behavior (run under ASan+UBSan). The
//      input is copied into a buffer of exactly its size so any read past the
//      end is caught.
//   2. If lobwire accepts the input, the simdjson On Demand reference also
//      accepts it and produces identical structs. lobwire is the stricter
//      parser (it rejects string escapes), so the converse is not checked.
//
// Seed corpus: fixtures/hyperliquid/messages.jsonl split into one file per
// line (see .github/workflows/ci.yml, fuzz job). Dictionary: hl.dict.

#include <lobwire/hl/messages.hpp>

#include "hl_simdjson.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

namespace {

using namespace lobwire::hl;

const CoinTable& Coins() {
  static const CoinTable table = [] {
    CoinTable t;
    Scale s;
    // Same coins and scales as fixtures/hyperliquid/coins.txt.
    perp_scale(5, s);
    t.add("BTC", s);
    perp_scale(4, s);
    t.add("ETH", s);
    perp_scale(2, s);
    t.add("SOL", s);
    perp_scale(0, s);
    t.add("kPEPE", s);
    spot_scale(2, s);
    t.add("@1", s);
    return t;
  }();
  return table;
}

bool Same(const Message& a, const Message& b) {
  if (a.channel != b.channel) return false;
  switch (a.channel) {
    case Channel::kL2Book: return a.book == b.book;
    case Channel::kBbo: return a.bbo == b.bbo;
    case Channel::kTrades:
      if (a.trade_count != b.trade_count) return false;
      for (std::size_t i = 0; i < a.trade_count; ++i) {
        if (!(a.trades()[i] == b.trades()[i])) return false;
      }
      return true;
    case Channel::kNone: return false;
  }
  return false;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  static std::vector<Trade> buf_a(64);
  static std::vector<Trade> buf_b(64);
  static Message a;
  static Message b;
  static reference::SimdjsonParser ref;
  a.trade_buf = buf_a;
  b.trade_buf = buf_b;

  const std::unique_ptr<char[]> exact(new char[size == 0 ? 1 : size]);
  for (std::size_t i = 0; i < size; ++i) exact[i] = static_cast<char>(data[i]);
  const ParseResult r = parse_message(std::string_view(exact.get(), size), Coins(), a);
  if (!r.ok()) return 0;
  if (r.offset != size) std::abort();  // accepted input must be fully consumed

  const simdjson::padded_string padded(reinterpret_cast<const char*>(data), size);
  const ParseError e = ref.parse(padded, Coins(), b);
  if (e != ParseError::kOk || !Same(a, b)) std::abort();
  return 0;
}
