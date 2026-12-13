// Hyperliquid l2Book, trades, and bbo parser built on simdjson On Demand.
//
// The v0.2 baseline and the differential-test reference for
// lobwire::hl::parse_message. It produces the same structs and enforces the
// same shape contract (exact key sets, duplicates and unknown keys rejected,
// channel first, exact decimals through the same parse_decimal), so a
// benchmark compares JSON handling, not different amounts of validation.
//
// Known differences, all in the direction "lobwire rejects, simdjson accepts":
// simdjson unescapes strings ("BTC" is BTC); lobwire rejects escapes.
// Error codes for rejected input may differ; only acceptance and output are
// compared.
//
// Input must be a simdjson padded_string_view (SIMDJSON_PADDING readable
// bytes past the end).

#pragma once

#include <lobwire/hl/messages.hpp>

#include <simdjson.h>

namespace lobwire::hl::reference {

class SimdjsonParser {
 public:
  // Allocates the simdjson parser's buffers for documents up to max_bytes,
  // so parse() does not allocate for inputs within that size.
  explicit SimdjsonParser(std::size_t max_bytes = 1 << 20);

  ParseError parse(simdjson::padded_string_view json, const CoinTable& coins, Message& out) noexcept;

 private:
  simdjson::ondemand::parser parser_;
};

}  // namespace lobwire::hl::reference
