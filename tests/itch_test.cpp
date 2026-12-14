// Tests for the ITCH 5.0 decoder and BinaryFILE replay
// (include/lobwire/itch/itch.hpp).
//
// The oracle is fixtures/itch/expected.txt, written by
// scripts/gen-itch-fixtures.py from the field values before it encodes them,
// so it does not depend on any decoder. The generator shares no code or
// tables with the parser.

#include <lobwire/itch/itch.hpp>

#include "support/itch_fixtures.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

namespace {

using namespace lobwire::itch;
namespace fx = lobwire::itch::fixtures;

const std::string kDir = LOBWIRE_FIXTURE_DIR "/itch";

const std::vector<fx::Bytes>& messages() {
  static const std::vector<fx::Bytes> m = fx::load_messages(kDir);
  return m;
}

const std::vector<std::string>& expected() {
  static const std::vector<std::string> e = fx::load_expected(kDir);
  return e;
}

constexpr std::array<MsgType, kMessageTypeCount> kAllTypes = {
    MsgType::kSystemEvent,       MsgType::kStockDirectory,         MsgType::kStockTradingAction,
    MsgType::kRegShoRestriction, MsgType::kMarketParticipantPosition, MsgType::kMwcbDeclineLevel,
    MsgType::kMwcbStatus,        MsgType::kIpoQuotingPeriodUpdate, MsgType::kLuldAuctionCollar,
    MsgType::kOperationalHalt,   MsgType::kAddOrder,               MsgType::kAddOrderMpid,
    MsgType::kOrderExecuted,     MsgType::kOrderExecutedWithPrice, MsgType::kOrderCancel,
    MsgType::kOrderDelete,       MsgType::kOrderReplace,           MsgType::kTrade,
    MsgType::kCrossTrade,        MsgType::kBrokenTrade,            MsgType::kNoii,
    MsgType::kRpii,              MsgType::kDlcrPriceDiscovery,
};

// Counts handler calls of any type.
struct Counter {
  std::size_t calls = 0;
  template <class T>
  void operator()(const T&) noexcept {
    ++calls;
  }
};

std::string decode_line(std::span<const std::byte> m, Error* err = nullptr) {
  fx::Formatter f;
  const Error e = decode(m, f);
  if (err) *err = e;
  return f.line;
}

fx::Bytes bytes(std::initializer_list<int> v) {
  fx::Bytes out;
  for (int b : v) out.push_back(static_cast<std::byte>(b));
  return out;
}

TEST(Itch, LengthTableHasExactlyTheSpecTypes) {
  std::size_t nonzero = 0;
  for (std::uint8_t len : kMessageLength) nonzero += len != 0 ? 1 : 0;
  EXPECT_EQ(nonzero, kMessageTypeCount);
  for (MsgType t : kAllTypes) EXPECT_GE(message_length(t), kCommonLen + 1) << static_cast<char>(t);
}

TEST(Itch, EveryTypeDecodesToItsOwnStruct) {
  // A zeroed message of each type with a valid side dispatches to the struct
  // whose kType is that type: the switch has no crossed wires.
  for (MsgType t : kAllTypes) {
    fx::Bytes m(message_length(t), std::byte{0});
    m[0] = static_cast<std::byte>(t);
    if (t == MsgType::kAddOrder || t == MsgType::kAddOrderMpid) m[19] = std::byte{'B'};
    MsgType seen{};
    std::size_t calls = 0;
    const Error e = decode(m, [&](const auto& msg) {
      seen = std::remove_cvref_t<decltype(msg)>::kType;
      ++calls;
    });
    EXPECT_EQ(e, Error::kOk) << static_cast<char>(t);
    EXPECT_EQ(calls, 1u);
    EXPECT_EQ(seen, t);
  }
}

TEST(Itch, FixturesCoverEveryType) {
  std::set<char> types;
  for (const fx::Bytes& m : messages()) types.insert(static_cast<char>(m.at(0)));
  EXPECT_EQ(types.size(), kMessageTypeCount);
}

TEST(Itch, FixturesMatchGeneratorOracle) {
  ASSERT_EQ(messages().size(), expected().size());
  ASSERT_GT(messages().size(), 1000u);
  for (std::size_t i = 0; i < messages().size(); ++i) {
    Error e{};
    const std::string got = decode_line(messages()[i], &e);
    ASSERT_EQ(e, Error::kOk) << "message " << i << ": " << to_string(e);
    ASSERT_EQ(got, expected()[i]) << "message " << i;
  }
}

// One message laid out by hand from the spec's offset table (1.3.1 Add
// Order), not from the generator, with distinct bytes in every field so a
// wrong offset or byte order shows.
TEST(Itch, AddOrderByHandFromSpecOffsets) {
  const fx::Bytes m = bytes({
      'A',                                             // 0 type
      0x01, 0x02,                                      // 1 locate
      0x03, 0x04,                                      // 3 tracking
      0x05, 0x06, 0x07, 0x08, 0x09, 0x0a,              // 5 timestamp u48
      0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,  // 11 order ref
      'S',                                             // 19 side
      0x21, 0x22, 0x23, 0x24,                          // 20 shares
      'L', 'W', 'X', ' ', ' ', ' ', ' ', ' ',          // 24 stock
      0x31, 0x32, 0x33, 0x34,                          // 32 price
  });
  ASSERT_EQ(m.size(), 36u);
  AddOrder got{};
  Error e = decode(m, [&](const auto& msg) {
    if constexpr (std::is_same_v<std::remove_cvref_t<decltype(msg)>, AddOrder>) got = msg;
  });
  ASSERT_EQ(e, Error::kOk);
  EXPECT_EQ(got.c.stock_locate, 0x0102u);
  EXPECT_EQ(got.c.tracking_number, 0x0304u);
  EXPECT_EQ(got.c.timestamp, 0x05060708090aull);
  EXPECT_EQ(got.order_ref, 0x1112131415161718ull);
  EXPECT_EQ(got.side, 'S');
  EXPECT_EQ(got.shares, 0x21222324u);
  EXPECT_EQ(std::string(got.stock.data(), 8), "LWX     ");
  EXPECT_EQ(got.price, 0x31323334u);
}

TEST(Itch, UnalignedInputDecodesTheSame) {
  for (std::size_t shift = 1; shift < 8; ++shift) {
    for (std::size_t i = 0; i < messages().size(); i += 7) {
      fx::Bytes buf(shift, std::byte{0xee});
      buf.insert(buf.end(), messages()[i].begin(), messages()[i].end());
      ASSERT_EQ(decode_line(std::span(buf).subspan(shift)), expected()[i]) << shift << " " << i;
    }
  }
}

TEST(Itch, EmptyInputIsRejected) {
  Counter c;
  EXPECT_EQ(decode({}, c), Error::kEmpty);
  EXPECT_EQ(c.calls, 0u);
}

TEST(Itch, UnknownTypeIsReportedNotDecoded) {
  for (int b = 0; b < 256; ++b) {
    if (kMessageLength[static_cast<std::size_t>(b)] != 0) continue;
    fx::Bytes m(40, std::byte{0});
    m[0] = static_cast<std::byte>(b);
    Counter c;
    EXPECT_EQ(decode(m, c), Error::kUnknownType) << b;
    EXPECT_EQ(c.calls, 0u);
  }
}

TEST(Itch, AnyLengthOtherThanTheSpecsIsRejected) {
  for (MsgType t : kAllTypes) {
    const std::size_t want = message_length(t);
    for (std::size_t len : {std::size_t{1}, want - 1, want + 1, want + 64}) {
      fx::Bytes m(len, std::byte{'B'});
      m[0] = static_cast<std::byte>(t);
      Counter c;
      EXPECT_EQ(decode(m, c), Error::kLengthMismatch) << static_cast<char>(t) << " len " << len;
      EXPECT_EQ(c.calls, 0u);
    }
  }
}

TEST(Itch, AddOrderSideMustBeBuyOrSell) {
  for (MsgType t : {MsgType::kAddOrder, MsgType::kAddOrderMpid}) {
    for (int side = 0; side < 256; ++side) {
      fx::Bytes m(message_length(t), std::byte{0});
      m[0] = static_cast<std::byte>(t);
      m[19] = static_cast<std::byte>(side);
      Counter c;
      const Error want = (side == 'B' || side == 'S') ? Error::kOk : Error::kBadSide;
      EXPECT_EQ(decode(m, c), want) << static_cast<char>(t) << " side " << side;
      EXPECT_EQ(c.calls, want == Error::kOk ? 1u : 0u);
    }
  }
}

TEST(Itch, CodeFieldsOutsideTheSpecListsPassThrough) {
  // Trade side (always 'B' on the live feed since 2014) and NOII imbalance
  // direction are not validated; see the header comment for why.
  fx::Bytes p(message_length(MsgType::kTrade), std::byte{0});
  p[0] = std::byte{'P'};
  p[19] = std::byte{'?'};
  Trade got{};
  ASSERT_EQ(decode(p, [&](const auto& m) {
              if constexpr (std::is_same_v<std::remove_cvref_t<decltype(m)>, Trade>) got = m;
            }),
            Error::kOk);
  EXPECT_EQ(got.side, '?');
}

// --- Replay -----------------------------------------------------------------

struct Collector {
  std::vector<std::string> lines;
  fx::Formatter f;
  template <class T>
  void operator()(const T& m) {
    f(m);
    lines.push_back(f.line);
  }
};

TEST(ItchReplay, WholeFileMatchesOracle) {
  const fx::Bytes file = fx::to_binaryfile(messages());
  Collector c;
  const ReplayResult r = replay(file, c);
  ASSERT_TRUE(r.ok()) << to_string(r.error) << " at " << r.offset;
  EXPECT_TRUE(r.end_of_session);
  EXPECT_EQ(r.messages, messages().size());
  EXPECT_EQ(r.unknown, 0u);
  EXPECT_EQ(r.offset, file.size());
  EXPECT_EQ(c.lines, expected());
}

TEST(ItchReplay, FileWithoutEndMarkerIsAcceptedAsIncomplete) {
  const fx::Bytes file = fx::to_binaryfile(messages(), /*end_marker=*/false);
  Counter c;
  const ReplayResult r = replay(file, c);
  ASSERT_TRUE(r.ok());
  EXPECT_FALSE(r.end_of_session);
  EXPECT_EQ(r.messages, messages().size());
  EXPECT_EQ(c.calls, messages().size());
}

TEST(ItchReplay, EmptyFileIsEmptyIncompleteSession) {
  Counter c;
  const ReplayResult r = replay({}, c);
  EXPECT_TRUE(r.ok());
  EXPECT_FALSE(r.end_of_session);
  EXPECT_EQ(r.messages, 0u);
}

TEST(ItchReplay, EveryPrefixIsCleanAtABoundaryAndTruncatedElsewhere) {
  const std::vector<fx::Bytes> few(messages().begin(), messages().begin() + 40);
  const fx::Bytes file = fx::to_binaryfile(few, /*end_marker=*/false);
  std::set<std::size_t> boundaries{0};
  std::size_t pos = 0;
  for (const fx::Bytes& m : few) boundaries.insert(pos += 2 + m.size());
  for (std::size_t len = 0; len <= file.size(); ++len) {
    Counter c;
    const ReplayResult r = replay(std::span(file).first(len), c);
    if (boundaries.contains(len)) {
      EXPECT_TRUE(r.ok()) << len;
      EXPECT_EQ(r.offset, len);
    } else {
      EXPECT_EQ(r.error, Error::kTruncated) << len;
      // The offset names the start of the message that is cut off.
      EXPECT_TRUE(boundaries.contains(r.offset)) << len;
      EXPECT_LE(r.offset, len);
    }
    EXPECT_EQ(c.calls, r.messages);
  }
}

TEST(ItchReplay, UnknownTypesAreCountedAndSkipped) {
  std::vector<fx::Bytes> msgs(messages().begin(), messages().begin() + 30);
  msgs.insert(msgs.begin() + 5, bytes({'Z', 1, 2, 3}));
  msgs.insert(msgs.begin() + 17, fx::Bytes(300, std::byte{0x00}));  // type 0x00, long
  const fx::Bytes file = fx::to_binaryfile(msgs);
  Counter c;
  const ReplayResult r = replay(file, c);
  ASSERT_TRUE(r.ok()) << to_string(r.error);
  EXPECT_EQ(r.unknown, 2u);
  EXPECT_EQ(r.messages, 30u);
  EXPECT_EQ(c.calls, 30u);
  EXPECT_TRUE(r.end_of_session);
}

TEST(ItchReplay, KnownTypeWithWrongLengthStopsAtThatMessage) {
  std::vector<fx::Bytes> msgs(messages().begin(), messages().begin() + 10);
  msgs[6].push_back(std::byte{0});
  const fx::Bytes file = fx::to_binaryfile(msgs);
  std::size_t offset = 0;
  for (std::size_t i = 0; i < 6; ++i) offset += 2 + msgs[i].size();
  Counter c;
  const ReplayResult r = replay(file, c);
  EXPECT_EQ(r.error, Error::kLengthMismatch);
  EXPECT_EQ(r.offset, offset);
  EXPECT_EQ(r.messages, 6u);
  EXPECT_EQ(c.calls, 6u);
}

TEST(ItchReplay, BadSideStopsTheReplay) {
  std::vector<fx::Bytes> msgs(messages().begin(), messages().end());
  const auto it = std::find_if(msgs.begin(), msgs.end(),
                               [](const fx::Bytes& m) { return m[0] == std::byte{'A'}; });
  ASSERT_NE(it, msgs.end());
  (*it)[19] = std::byte{'X'};
  Counter c;
  const ReplayResult r = replay(fx::to_binaryfile(msgs), c);
  EXPECT_EQ(r.error, Error::kBadSide);
  EXPECT_EQ(r.messages, static_cast<std::uint64_t>(it - msgs.begin()));
}

TEST(ItchReplay, BytesAfterEndOfSessionAreRejected) {
  std::vector<fx::Bytes> msgs(messages().begin(), messages().begin() + 3);
  fx::Bytes file = fx::to_binaryfile(msgs);
  const std::size_t marker_end = file.size();
  file.push_back(std::byte{0});
  Counter c;
  const ReplayResult r = replay(file, c);
  EXPECT_EQ(r.error, Error::kTrailingBytes);
  EXPECT_EQ(r.offset, marker_end);
  EXPECT_TRUE(r.end_of_session);
  EXPECT_EQ(r.messages, 3u);
}

}  // namespace
