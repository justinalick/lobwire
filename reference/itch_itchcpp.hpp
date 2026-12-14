// bbalouki/itchcpp (pinned in cmake/Dependencies.cmake) behind lobwire's ITCH
// message structs: the v0.4 baseline and the differential-test reference for
// lobwire::itch::decode and replay.
//
// itchcpp is an independent implementation of the ITCH 5.0 spec. Agreement
// on every fixture checks that lobwire's field offsets match a second
// reading of the spec, which the synthetic generator (written by the same
// author as the parser) cannot do.
//
// Known policy differences, handled by the differential test, not hidden:
//   - itchcpp accepts a message longer than the spec's length and ignores
//     the extra bytes; lobwire rejects it (kLengthMismatch).
//   - itchcpp does not check the Add Order side; lobwire requires B or S.
//   - itchcpp skips a message shorter than the spec's length and goes on;
//     lobwire stops the replay.
//   - itchcpp treats a zero-length BinaryFILE message as padding and goes
//     on; lobwire treats it as the end of the session (BinaryFILE 1.00).
//
// Not hot path: the conversion to lobwire structs and the std::vector are
// for tests. Benchmarks call itchcpp directly.

#pragma once

#include <lobwire/itch/itch.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <variant>
#include <vector>

namespace lobwire::itch::reference {

using AnyMessage =
    std::variant<SystemEvent, StockDirectory, StockTradingAction, RegShoRestriction,
                 MarketParticipantPosition, MwcbDeclineLevel, MwcbStatus, IpoQuotingPeriodUpdate,
                 LuldAuctionCollar, OperationalHalt, AddOrder, AddOrderMpid, OrderExecuted,
                 OrderExecutedWithPrice, OrderCancel, OrderDelete, OrderReplace, Trade, CrossTrade,
                 BrokenTrade, Noii, Rpii, DlcrPriceDiscovery>;

struct ItchcppResult {
  std::vector<AnyMessage> messages;
  std::uint64_t unknown = 0;    // itchcpp's unknown-type count
  std::uint64_t malformed = 0;  // itchcpp's short-message and truncation count
  bool truncated = false;       // itchcpp stopped at an incomplete frame
};

// Parses a BinaryFILE with itchcpp's eager parser (itch::Parser) and converts
// every message to the lobwire struct for its type.
ItchcppResult parse_itchcpp(std::span<const std::byte> file);

}  // namespace lobwire::itch::reference
