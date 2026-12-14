// Typed Binance spot SBE market data messages and the hand-written decoder
// entry point.
//
// Source: the Binance spot SBE stream schema stream_1_0.xml (schema id 1,
// version 0, semanticVersion 5.2, little-endian), published in
// github.com/binance/binance-spot-api-docs under sbe/schemas/ and last changed
// in commit bed5d35 (verified 2026-12-14). The schema file is not committed;
// scripts/fetch-binance-schema.sh downloads it at that commit and checks its
// SHA-256. Streams and update speeds: sbe-market-data-streams.md in the same
// repository (verified 2026-12-14).
//
// Each websocket binary frame carries exactly one SBE message:
//
//   messageHeader (8 bytes) | root block | repeating groups | symbol
//
// Prices and quantities are decimal floating point: an int64 mantissa with an
// int8 exponent that the message carries once for all prices (priceExponent)
// and once for all quantities (qtyExponent). The decoder returns mantissas and
// exponents exactly as sent. Rescaling to a per-symbol fixed point belongs to
// whoever keeps the book (v0.5), and doing it here would lose the guarantee
// that decode is exact.
//
// Timestamps are microseconds since the Unix epoch, as sent.
//
// Hot path: decode does no allocation, throws nothing, and takes no locks.
// All output storage is owned by the caller and reused across calls.

#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace lobwire::binance {

// The decoder reads fields with memcpy into native integers. Both target
// platforms (x86-64, AArch64 Linux) are little-endian, like the schema. A
// big-endian port would need a byte swap per field.
static_assert(std::endian::native == std::endian::little, "SBE decoder assumes a little-endian host");

inline constexpr std::uint16_t kSchemaId = 1;
inline constexpr std::uint16_t kSchemaVersion = 0;

enum class TemplateId : std::uint16_t {
  kTrades = 10000,         // TradesStreamEvent, <symbol>@trade
  kBestBidAsk = 10001,     // BestBidAskStreamEvent, <symbol>@bestBidAsk
  kDepthSnapshot = 10002,  // DepthSnapshotStreamEvent, <symbol>@depth20
  kDepthDiff = 10003,      // DepthDiffStreamEvent, <symbol>@depth
};

// Wire sizes from the schema, in bytes. A block length on the wire may be
// larger (a schema extension appends fields); it may never be smaller.
namespace wire {
inline constexpr std::size_t kHeaderLen = 8;       // blockLength, templateId, schemaId, version (u16 each)
inline constexpr std::size_t kGroupHeaderLen = 6;  // groupSizeEncoding: blockLength u16, numInGroup u32
inline constexpr std::size_t kGroup16HeaderLen = 4;  // groupSize16Encoding: blockLength u16, numInGroup u16
inline constexpr std::size_t kTradesRootLen = 18;
inline constexpr std::size_t kBestBidAskRootLen = 50;
inline constexpr std::size_t kDepthSnapshotRootLen = 18;
inline constexpr std::size_t kDepthDiffRootLen = 26;
inline constexpr std::size_t kTradeEntryLen = 25;  // id, price, qty (i64), isBuyerMaker (u8)
inline constexpr std::size_t kLevelEntryLen = 16;  // price, qty (i64)
// groupSizeEncoding.numInGroup is uint32 with maxValue 2147483647.
inline constexpr std::uint32_t kMaxNumInGroup = 2147483647u;
}  // namespace wire

struct Level {
  std::int64_t price = 0;  // mantissa, scaled by 10^price_exponent
  std::int64_t qty = 0;    // mantissa, scaled by 10^qty_exponent; 0 in a diff removes the level

  friend constexpr bool operator==(const Level&, const Level&) noexcept = default;
};

// One entry of TradesStreamEvent.trades. isBestMatch is a constant (True) in
// the schema and is not on the wire, so it is not stored.
struct Trade {
  std::int64_t id = 0;
  std::int64_t price = 0;
  std::int64_t qty = 0;
  bool is_buyer_maker = false;

  friend constexpr bool operator==(const Trade&, const Trade&) noexcept = default;
};

enum class DecodeError : std::uint8_t {
  kOk = 0,
  kTruncated,         // the input ends before a length on the wire says it should
  kTrailingBytes,     // bytes left after the symbol: one frame is one message
  kSchemaId,          // header schemaId is not 1
  kSchemaVersion,     // header version is not 0 (see decode for the policy)
  kUnknownTemplate,   // templateId is not one of the four stream events
  kBlockLength,       // a root or group block is shorter than the schema says
  kGroupCount,        // trades numInGroup above the schema's maxValue
  kBadEnum,           // isBuyerMaker is not 0 or 1
  kEmptySymbol,       // symbol length 0
  kTooManyEntries,    // more group entries than the caller's buffer holds
};

const char* to_string(DecodeError e) noexcept;

struct DecodeResult {
  DecodeError error = DecodeError::kOk;
  std::uint32_t offset = 0;  // byte offset at which the error was detected; on success, bytes consumed

  constexpr bool ok() const noexcept { return error == DecodeError::kOk; }
};

// Caller-owned output, reused across calls. Fields not used by the decoded
// template keep stale values; on error the whole struct is unspecified.
//
// symbol points into the input buffer and is valid only while that buffer is.
struct Message {
  TemplateId type = TemplateId::kTrades;
  std::string_view symbol;  // UTF-8 as sent; may be non-ASCII
  std::int64_t event_time = 0;
  std::int8_t price_exponent = 0;
  std::int8_t qty_exponent = 0;

  // kTrades
  std::int64_t transact_time = 0;
  std::span<Trade> trade_buf{};
  std::size_t trade_count = 0;

  // kBestBidAsk and kDepthSnapshot
  std::int64_t book_update_id = 0;
  // kDepthDiff
  std::int64_t first_book_update_id = 0;
  std::int64_t last_book_update_id = 0;

  // kBestBidAsk
  Level bid{};
  Level ask{};

  // kDepthSnapshot and kDepthDiff
  std::span<Level> bid_buf{};
  std::span<Level> ask_buf{};
  std::size_t bid_count = 0;
  std::size_t ask_count = 0;

  std::span<const Trade> trades() const noexcept { return trade_buf.first(trade_count); }
  std::span<const Level> bids() const noexcept { return bid_buf.first(bid_count); }
  std::span<const Level> asks() const noexcept { return ask_buf.first(ask_count); }
};

// Equality over the fields the decoded template defines (and, for groups, only
// the entries in use). Not hot path; for tests and the differential check.
bool same_message(const Message& a, const Message& b) noexcept;

// Decodes one websocket binary frame holding one SBE message.
//
// Contract:
//   - schemaId must be 1 and version must be 0. A newer version is rejected,
//     not decoded by block length: Binance can change field meanings between
//     versions, and the stream endpoint offers no version negotiation, so a
//     new version must be looked at before it is trusted. Failing closed
//     costs an outage until the decoder is updated; that is the intended
//     trade.
//   - Root and group block lengths are taken from the wire, as SBE requires,
//     and must be at least the schema's. Extra bytes in a block are skipped.
//   - isBuyerMaker must be 0 or 1. The symbol must be non-empty and is not
//     checked for valid UTF-8 (it is passed through, not interpreted).
//   - The message must end exactly at the end of the input.
//   - Input is read only within [frame.data(), frame.data() + frame.size());
//     no alignment or padding is required.
//   - A group with more entries than the caller's buffer is rejected
//     (kTooManyEntries), never truncated.
//
// Hot path.
DecodeResult decode(std::span<const std::byte> frame, Message& out) noexcept;

}  // namespace lobwire::binance
