// Typed Nasdaq TotalView-ITCH 5.0 messages, a single-message decoder, and a
// BinaryFILE replay loop.
//
// Sources (verified 2026-12-14; linked, never copied into the repository):
//   - Nasdaq TotalView-ITCH 5.0 specification, latest revision April 28, 2023
//     (adds the Direct Listing with Capital Raise message "O"):
//     https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf
//   - BinaryFILE 1.00, the framing of Nasdaq's historical ITCH files:
//     https://www.nasdaqtrader.com/content/technicalSupport/specifications/dataproducts/binaryfile.pdf
//
// Wire rules (spec, "Data Types"): integers are big-endian and unsigned;
// alpha fields are ASCII, left justified and right padded with spaces;
// Price(4) is a u32 with 4 implied decimals and Price(8) a u64 with 8;
// timestamps are u48 nanoseconds since midnight. Every message begins with
// type (1 byte), stock locate (u16), tracking number (u16), and timestamp
// (u48), so the common prefix is 11 bytes. Every message type has one fixed
// length; there is no block-length or version field to extend it.
//
// The decoder returns integers exactly as sent (prices stay in their implied
// decimal units) and alpha fields as raw bytes, padding included. Single-byte
// code fields are passed through without checking them against the spec's
// value lists, with one exception: the side of an Add Order (A, F), which a
// book cannot apply without, must be 'B' or 'S'. The reason is in
// docs/ITCH.md: Nasdaq adds code values without changing the protocol
// version (for example Imbalance Direction "P" in 2023), so rejecting an
// unlisted code would turn a harmless spec update into an outage.
//
// Hot path: decode and replay do no allocation, throw nothing, and take no
// locks. The handler the caller passes runs inside the hot path and must
// keep to the same rules if the caller wants the guarantee end to end.

#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace lobwire::itch {

// ---------------------------------------------------------------------------
// Big-endian loads. memcpy into a native integer, then swap on little-endian
// hosts; both compile to one load plus one bswap/rev, with no alignment
// requirement on the input.

namespace detail {

inline std::uint16_t bswap(std::uint16_t v) noexcept { return __builtin_bswap16(v); }
inline std::uint32_t bswap(std::uint32_t v) noexcept { return __builtin_bswap32(v); }
inline std::uint64_t bswap(std::uint64_t v) noexcept { return __builtin_bswap64(v); }

template <class T>
inline T load_be(const std::byte* p) noexcept {
  T v;
  std::memcpy(&v, p, sizeof v);
  if constexpr (std::endian::native == std::endian::little) {
    return bswap(v);
  } else {
    return v;
  }
}

// u48: a u16 then a u32, so the read never goes past the field.
inline std::uint64_t load_be48(const std::byte* p) noexcept {
  return (std::uint64_t{load_be<std::uint16_t>(p)} << 32) | load_be<std::uint32_t>(p + 2);
}

template <std::size_t N>
inline std::array<char, N> load_alpha(const std::byte* p) noexcept {
  std::array<char, N> a;
  std::memcpy(a.data(), p, N);
  return a;
}

inline char load_char(const std::byte* p) noexcept { return static_cast<char>(*p); }

}  // namespace detail

// ---------------------------------------------------------------------------
// Message types and lengths (spec section in comments).

enum class MsgType : char {
  kSystemEvent = 'S',                // 1.1
  kStockDirectory = 'R',             // 1.2.1
  kStockTradingAction = 'H',         // 1.2.2
  kRegShoRestriction = 'Y',          // 1.2.3
  kMarketParticipantPosition = 'L',  // 1.2.4
  kMwcbDeclineLevel = 'V',           // 1.2.5.1
  kMwcbStatus = 'W',                 // 1.2.5.2
  kIpoQuotingPeriodUpdate = 'K',     // 1.2.6
  kLuldAuctionCollar = 'J',          // 1.2.7
  kOperationalHalt = 'h',            // 1.2.8
  kAddOrder = 'A',                   // 1.3.1
  kAddOrderMpid = 'F',               // 1.3.2
  kOrderExecuted = 'E',              // 1.4.1
  kOrderExecutedWithPrice = 'C',     // 1.4.2
  kOrderCancel = 'X',                // 1.4.3
  kOrderDelete = 'D',                // 1.4.4
  kOrderReplace = 'U',               // 1.4.5
  kTrade = 'P',                      // 1.5.1
  kCrossTrade = 'Q',                 // 1.5.2
  kBrokenTrade = 'B',                // 1.5.3
  kNoii = 'I',                       // 1.6
  kRpii = 'N',                       // 1.7
  kDlcrPriceDiscovery = 'O',         // 1.8
};

inline constexpr std::size_t kMessageTypeCount = 23;
inline constexpr std::size_t kCommonLen = 11;  // type, locate, tracking, timestamp

// Wire length of each message type, from the offset tables in the spec;
// 0 for a byte that is not a message type.
inline constexpr std::array<std::uint8_t, 256> kMessageLength = [] {
  std::array<std::uint8_t, 256> t{};
  t['S'] = 12;
  t['R'] = 39;
  t['H'] = 25;
  t['Y'] = 20;
  t['L'] = 26;
  t['V'] = 35;
  t['W'] = 12;
  t['K'] = 28;
  t['J'] = 35;
  t['h'] = 21;
  t['A'] = 36;
  t['F'] = 40;
  t['E'] = 31;
  t['C'] = 36;
  t['X'] = 23;
  t['D'] = 19;
  t['U'] = 35;
  t['P'] = 44;
  t['Q'] = 40;
  t['B'] = 19;
  t['I'] = 50;
  t['N'] = 20;
  t['O'] = 48;
  return t;
}();

constexpr std::size_t message_length(MsgType t) noexcept {
  return kMessageLength[static_cast<unsigned char>(t)];
}

// ---------------------------------------------------------------------------
// Typed messages. Field order is wire order; byte offsets in comments.

using Symbol = std::array<char, 8>;  // right padded with spaces
using Mpid = std::array<char, 4>;
using Price4 = std::uint32_t;  // 4 implied decimal places
using Price8 = std::uint64_t;  // 8 implied decimal places

struct Common {
  std::uint16_t stock_locate = 0;     // 1; 0 for messages not tied to a stock
  std::uint16_t tracking_number = 0;  // 3
  std::uint64_t timestamp = 0;        // 5, u48 ns since midnight

  friend constexpr bool operator==(const Common&, const Common&) noexcept = default;
};

struct SystemEvent {
  static constexpr MsgType kType = MsgType::kSystemEvent;
  Common c;
  char event_code = 0;  // 11
  friend constexpr bool operator==(const SystemEvent&, const SystemEvent&) noexcept = default;
};

struct StockDirectory {
  static constexpr MsgType kType = MsgType::kStockDirectory;
  Common c;
  Symbol stock{};                       // 11
  char market_category = 0;             // 19
  char financial_status = 0;            // 20
  std::uint32_t round_lot_size = 0;     // 21
  char round_lots_only = 0;             // 25
  char issue_classification = 0;        // 26
  std::array<char, 2> issue_subtype{};  // 27
  char authenticity = 0;                // 29
  char short_sale_threshold = 0;        // 30
  char ipo_flag = 0;                    // 31
  char luld_tier = 0;                   // 32
  char etp_flag = 0;                    // 33
  std::uint32_t etp_leverage_factor = 0;  // 34
  char inverse = 0;                     // 38
  friend constexpr bool operator==(const StockDirectory&, const StockDirectory&) noexcept = default;
};

struct StockTradingAction {
  static constexpr MsgType kType = MsgType::kStockTradingAction;
  Common c;
  Symbol stock{};             // 11
  char trading_state = 0;     // 19
  char reserved = 0;          // 20
  std::array<char, 4> reason{};  // 21
  friend constexpr bool operator==(const StockTradingAction&, const StockTradingAction&) noexcept = default;
};

struct RegShoRestriction {
  static constexpr MsgType kType = MsgType::kRegShoRestriction;
  Common c;
  Symbol stock{};           // 11
  char reg_sho_action = 0;  // 19
  friend constexpr bool operator==(const RegShoRestriction&, const RegShoRestriction&) noexcept = default;
};

struct MarketParticipantPosition {
  static constexpr MsgType kType = MsgType::kMarketParticipantPosition;
  Common c;
  Mpid mpid{};                     // 11
  Symbol stock{};                  // 15
  char primary_market_maker = 0;   // 23
  char market_maker_mode = 0;      // 24
  char participant_state = 0;      // 25
  friend constexpr bool operator==(const MarketParticipantPosition&,
                                   const MarketParticipantPosition&) noexcept = default;
};

struct MwcbDeclineLevel {
  static constexpr MsgType kType = MsgType::kMwcbDeclineLevel;
  Common c;
  Price8 level1 = 0;  // 11
  Price8 level2 = 0;  // 19
  Price8 level3 = 0;  // 27
  friend constexpr bool operator==(const MwcbDeclineLevel&, const MwcbDeclineLevel&) noexcept = default;
};

struct MwcbStatus {
  static constexpr MsgType kType = MsgType::kMwcbStatus;
  Common c;
  char breached_level = 0;  // 11
  friend constexpr bool operator==(const MwcbStatus&, const MwcbStatus&) noexcept = default;
};

struct IpoQuotingPeriodUpdate {
  static constexpr MsgType kType = MsgType::kIpoQuotingPeriodUpdate;
  Common c;
  Symbol stock{};                  // 11
  std::uint32_t release_time = 0;  // 19, seconds since midnight
  char release_qualifier = 0;      // 23
  Price4 ipo_price = 0;            // 24
  friend constexpr bool operator==(const IpoQuotingPeriodUpdate&,
                                   const IpoQuotingPeriodUpdate&) noexcept = default;
};

struct LuldAuctionCollar {
  static constexpr MsgType kType = MsgType::kLuldAuctionCollar;
  Common c;
  Symbol stock{};               // 11
  Price4 reference_price = 0;   // 19
  Price4 upper_price = 0;       // 23
  Price4 lower_price = 0;       // 27
  std::uint32_t extension = 0;  // 31
  friend constexpr bool operator==(const LuldAuctionCollar&, const LuldAuctionCollar&) noexcept = default;
};

struct OperationalHalt {
  static constexpr MsgType kType = MsgType::kOperationalHalt;
  Common c;
  Symbol stock{};        // 11
  char market_code = 0;  // 19
  char halt_action = 0;  // 20
  friend constexpr bool operator==(const OperationalHalt&, const OperationalHalt&) noexcept = default;
};

struct AddOrder {
  static constexpr MsgType kType = MsgType::kAddOrder;
  Common c;
  std::uint64_t order_ref = 0;  // 11
  char side = 0;                // 19, 'B' or 'S' (checked)
  std::uint32_t shares = 0;     // 20
  Symbol stock{};               // 24
  Price4 price = 0;             // 32
  friend constexpr bool operator==(const AddOrder&, const AddOrder&) noexcept = default;
};

struct AddOrderMpid {
  static constexpr MsgType kType = MsgType::kAddOrderMpid;
  Common c;
  std::uint64_t order_ref = 0;  // 11
  char side = 0;                // 19, 'B' or 'S' (checked)
  std::uint32_t shares = 0;     // 20
  Symbol stock{};               // 24
  Price4 price = 0;             // 32
  Mpid attribution{};           // 36
  friend constexpr bool operator==(const AddOrderMpid&, const AddOrderMpid&) noexcept = default;
};

struct OrderExecuted {
  static constexpr MsgType kType = MsgType::kOrderExecuted;
  Common c;
  std::uint64_t order_ref = 0;        // 11
  std::uint32_t executed_shares = 0;  // 19
  std::uint64_t match_number = 0;     // 23
  friend constexpr bool operator==(const OrderExecuted&, const OrderExecuted&) noexcept = default;
};

struct OrderExecutedWithPrice {
  static constexpr MsgType kType = MsgType::kOrderExecutedWithPrice;
  Common c;
  std::uint64_t order_ref = 0;        // 11
  std::uint32_t executed_shares = 0;  // 19
  std::uint64_t match_number = 0;     // 23
  char printable = 0;                 // 31
  Price4 execution_price = 0;         // 32
  friend constexpr bool operator==(const OrderExecutedWithPrice&,
                                   const OrderExecutedWithPrice&) noexcept = default;
};

struct OrderCancel {
  static constexpr MsgType kType = MsgType::kOrderCancel;
  Common c;
  std::uint64_t order_ref = 0;         // 11
  std::uint32_t cancelled_shares = 0;  // 19
  friend constexpr bool operator==(const OrderCancel&, const OrderCancel&) noexcept = default;
};

struct OrderDelete {
  static constexpr MsgType kType = MsgType::kOrderDelete;
  Common c;
  std::uint64_t order_ref = 0;  // 11
  friend constexpr bool operator==(const OrderDelete&, const OrderDelete&) noexcept = default;
};

struct OrderReplace {
  static constexpr MsgType kType = MsgType::kOrderReplace;
  Common c;
  std::uint64_t original_order_ref = 0;  // 11
  std::uint64_t new_order_ref = 0;       // 19
  std::uint32_t shares = 0;              // 27
  Price4 price = 0;                      // 31
  friend constexpr bool operator==(const OrderReplace&, const OrderReplace&) noexcept = default;
};

// Trade against a non-displayed order. Since 2010 the order ref is 0 and
// since 2014 the side is always 'B' (spec 1.5.1); both are passed through.
struct Trade {
  static constexpr MsgType kType = MsgType::kTrade;
  Common c;
  std::uint64_t order_ref = 0;     // 11
  char side = 0;                   // 19
  std::uint32_t shares = 0;        // 20
  Symbol stock{};                  // 24
  Price4 price = 0;                // 32
  std::uint64_t match_number = 0;  // 36
  friend constexpr bool operator==(const Trade&, const Trade&) noexcept = default;
};

struct CrossTrade {
  static constexpr MsgType kType = MsgType::kCrossTrade;
  Common c;
  std::uint64_t shares = 0;        // 11 (u64 here, unlike every other shares field)
  Symbol stock{};                  // 19
  Price4 cross_price = 0;          // 27
  std::uint64_t match_number = 0;  // 31
  char cross_type = 0;             // 39
  friend constexpr bool operator==(const CrossTrade&, const CrossTrade&) noexcept = default;
};

struct BrokenTrade {
  static constexpr MsgType kType = MsgType::kBrokenTrade;
  Common c;
  std::uint64_t match_number = 0;  // 11
  friend constexpr bool operator==(const BrokenTrade&, const BrokenTrade&) noexcept = default;
};

struct Noii {
  static constexpr MsgType kType = MsgType::kNoii;
  Common c;
  std::uint64_t paired_shares = 0;     // 11
  std::uint64_t imbalance_shares = 0;  // 19
  char imbalance_direction = 0;        // 27
  Symbol stock{};                      // 28
  Price4 far_price = 0;                // 36
  Price4 near_price = 0;               // 40
  Price4 current_reference_price = 0;  // 44
  char cross_type = 0;                 // 48
  char price_variation = 0;            // 49
  friend constexpr bool operator==(const Noii&, const Noii&) noexcept = default;
};

struct Rpii {
  static constexpr MsgType kType = MsgType::kRpii;
  Common c;
  Symbol stock{};          // 11
  char interest_flag = 0;  // 19
  friend constexpr bool operator==(const Rpii&, const Rpii&) noexcept = default;
};

struct DlcrPriceDiscovery {
  static constexpr MsgType kType = MsgType::kDlcrPriceDiscovery;
  Common c;
  Symbol stock{};                         // 11
  char open_eligibility = 0;              // 19
  Price4 min_price = 0;                   // 20
  Price4 max_price = 0;                   // 24
  Price4 near_execution_price = 0;        // 28
  std::uint64_t near_execution_time = 0;  // 32 (spec: Integer, 8 bytes; unit not stated)
  Price4 lower_collar = 0;                // 40
  Price4 upper_collar = 0;                // 44
  friend constexpr bool operator==(const DlcrPriceDiscovery&, const DlcrPriceDiscovery&) noexcept = default;
};

// ---------------------------------------------------------------------------
// Errors.

enum class Error : std::uint8_t {
  kOk = 0,
  kEmpty,           // decode: zero-length input
  kUnknownType,     // decode: first byte is not an ITCH 5.0 message type
  kLengthMismatch,  // decode: length differs from the spec's fixed length for the type
  kBadSide,         // decode: Add Order side is not 'B' or 'S'
  kTruncated,       // replay: the file ends inside a length prefix or a message
  kTrailingBytes,   // replay: bytes after the end-of-session marker
};

const char* to_string(Error e) noexcept;

// ---------------------------------------------------------------------------
// Single-message decode.

namespace detail {

inline Common load_common(const std::byte* p) noexcept {
  return Common{load_be<std::uint16_t>(p + 1), load_be<std::uint16_t>(p + 3), load_be48(p + 5)};
}

// Branchless on purpose. `s == 'B' || s == 'S'` (and the bitwise-or of the two
// compares) compiles under GCC 13 -O3 to a jump on the side value, which
// mispredicts on about half of a mixed B/S flow: measured 0.50 extra branch
// misses per Add Order on Sapphire Rapids (docs/v0.4-results.md, Finding 1).
// The product is zero only for 'B' or 'S' (|v - c| < 256, no overflow), and
// compiles to lea/sub/imul plus the never-taken jump to kBadSide.
inline bool valid_side(char s) noexcept {
  const int v = static_cast<unsigned char>(s);
  return (v - 'B') * (v - 'S') == 0;
}

}  // namespace detail

// Decodes one ITCH message (no length prefix) and calls handler(const T&)
// with the typed struct T for its type. The handler must accept every type
// above; a generic lambda or an overload set with a template fallback works.
//
// Contract:
//   - msg.size() must equal the spec's length for the type byte msg[0]
//     (kLengthMismatch otherwise, shorter or longer).
//   - An unknown type byte returns kUnknownType without calling the handler;
//     replay() uses the length prefix to skip it.
//   - AddOrder and AddOrderMpid sides must be 'B' or 'S' (kBadSide).
//   - On any error the handler is not called.
//   - Input is read only within msg; no alignment is required.
//
// Hot path.
template <class Handler>
inline Error decode(std::span<const std::byte> msg, Handler&& handler) noexcept {
  using namespace detail;
  if (msg.empty()) return Error::kEmpty;
  const unsigned char type = static_cast<unsigned char>(msg[0]);
  const std::size_t want = kMessageLength[type];
  if (want == 0) return Error::kUnknownType;
  if (msg.size() != want) return Error::kLengthMismatch;
  const std::byte* p = msg.data();
  const Common c = load_common(p);

  switch (static_cast<MsgType>(type)) {
    case MsgType::kSystemEvent:
      handler(SystemEvent{c, load_char(p + 11)});
      return Error::kOk;
    case MsgType::kStockDirectory:
      handler(StockDirectory{c, load_alpha<8>(p + 11), load_char(p + 19), load_char(p + 20),
                             load_be<std::uint32_t>(p + 21), load_char(p + 25), load_char(p + 26),
                             load_alpha<2>(p + 27), load_char(p + 29), load_char(p + 30),
                             load_char(p + 31), load_char(p + 32), load_char(p + 33),
                             load_be<std::uint32_t>(p + 34), load_char(p + 38)});
      return Error::kOk;
    case MsgType::kStockTradingAction:
      handler(StockTradingAction{c, load_alpha<8>(p + 11), load_char(p + 19), load_char(p + 20),
                                 load_alpha<4>(p + 21)});
      return Error::kOk;
    case MsgType::kRegShoRestriction:
      handler(RegShoRestriction{c, load_alpha<8>(p + 11), load_char(p + 19)});
      return Error::kOk;
    case MsgType::kMarketParticipantPosition:
      handler(MarketParticipantPosition{c, load_alpha<4>(p + 11), load_alpha<8>(p + 15),
                                        load_char(p + 23), load_char(p + 24), load_char(p + 25)});
      return Error::kOk;
    case MsgType::kMwcbDeclineLevel:
      handler(MwcbDeclineLevel{c, load_be<std::uint64_t>(p + 11), load_be<std::uint64_t>(p + 19),
                               load_be<std::uint64_t>(p + 27)});
      return Error::kOk;
    case MsgType::kMwcbStatus:
      handler(MwcbStatus{c, load_char(p + 11)});
      return Error::kOk;
    case MsgType::kIpoQuotingPeriodUpdate:
      handler(IpoQuotingPeriodUpdate{c, load_alpha<8>(p + 11), load_be<std::uint32_t>(p + 19),
                                     load_char(p + 23), load_be<std::uint32_t>(p + 24)});
      return Error::kOk;
    case MsgType::kLuldAuctionCollar:
      handler(LuldAuctionCollar{c, load_alpha<8>(p + 11), load_be<std::uint32_t>(p + 19),
                                load_be<std::uint32_t>(p + 23), load_be<std::uint32_t>(p + 27),
                                load_be<std::uint32_t>(p + 31)});
      return Error::kOk;
    case MsgType::kOperationalHalt:
      handler(OperationalHalt{c, load_alpha<8>(p + 11), load_char(p + 19), load_char(p + 20)});
      return Error::kOk;
    case MsgType::kAddOrder: {
      const char side = load_char(p + 19);
      if (!valid_side(side)) return Error::kBadSide;
      handler(AddOrder{c, load_be<std::uint64_t>(p + 11), side, load_be<std::uint32_t>(p + 20),
                       load_alpha<8>(p + 24), load_be<std::uint32_t>(p + 32)});
      return Error::kOk;
    }
    case MsgType::kAddOrderMpid: {
      const char side = load_char(p + 19);
      if (!valid_side(side)) return Error::kBadSide;
      handler(AddOrderMpid{c, load_be<std::uint64_t>(p + 11), side, load_be<std::uint32_t>(p + 20),
                           load_alpha<8>(p + 24), load_be<std::uint32_t>(p + 32),
                           load_alpha<4>(p + 36)});
      return Error::kOk;
    }
    case MsgType::kOrderExecuted:
      handler(OrderExecuted{c, load_be<std::uint64_t>(p + 11), load_be<std::uint32_t>(p + 19),
                            load_be<std::uint64_t>(p + 23)});
      return Error::kOk;
    case MsgType::kOrderExecutedWithPrice:
      handler(OrderExecutedWithPrice{c, load_be<std::uint64_t>(p + 11),
                                     load_be<std::uint32_t>(p + 19), load_be<std::uint64_t>(p + 23),
                                     load_char(p + 31), load_be<std::uint32_t>(p + 32)});
      return Error::kOk;
    case MsgType::kOrderCancel:
      handler(OrderCancel{c, load_be<std::uint64_t>(p + 11), load_be<std::uint32_t>(p + 19)});
      return Error::kOk;
    case MsgType::kOrderDelete:
      handler(OrderDelete{c, load_be<std::uint64_t>(p + 11)});
      return Error::kOk;
    case MsgType::kOrderReplace:
      handler(OrderReplace{c, load_be<std::uint64_t>(p + 11), load_be<std::uint64_t>(p + 19),
                           load_be<std::uint32_t>(p + 27), load_be<std::uint32_t>(p + 31)});
      return Error::kOk;
    case MsgType::kTrade:
      handler(Trade{c, load_be<std::uint64_t>(p + 11), load_char(p + 19),
                    load_be<std::uint32_t>(p + 20), load_alpha<8>(p + 24),
                    load_be<std::uint32_t>(p + 32), load_be<std::uint64_t>(p + 36)});
      return Error::kOk;
    case MsgType::kCrossTrade:
      handler(CrossTrade{c, load_be<std::uint64_t>(p + 11), load_alpha<8>(p + 19),
                         load_be<std::uint32_t>(p + 27), load_be<std::uint64_t>(p + 31),
                         load_char(p + 39)});
      return Error::kOk;
    case MsgType::kBrokenTrade:
      handler(BrokenTrade{c, load_be<std::uint64_t>(p + 11)});
      return Error::kOk;
    case MsgType::kNoii:
      handler(Noii{c, load_be<std::uint64_t>(p + 11), load_be<std::uint64_t>(p + 19),
                   load_char(p + 27), load_alpha<8>(p + 28), load_be<std::uint32_t>(p + 36),
                   load_be<std::uint32_t>(p + 40), load_be<std::uint32_t>(p + 44),
                   load_char(p + 48), load_char(p + 49)});
      return Error::kOk;
    case MsgType::kRpii:
      handler(Rpii{c, load_alpha<8>(p + 11), load_char(p + 19)});
      return Error::kOk;
    case MsgType::kDlcrPriceDiscovery:
      handler(DlcrPriceDiscovery{c, load_alpha<8>(p + 11), load_char(p + 19),
                                 load_be<std::uint32_t>(p + 20), load_be<std::uint32_t>(p + 24),
                                 load_be<std::uint32_t>(p + 28), load_be<std::uint64_t>(p + 32),
                                 load_be<std::uint32_t>(p + 40), load_be<std::uint32_t>(p + 44)});
      return Error::kOk;
  }
  // Unreachable: every byte with a nonzero kMessageLength has a case above
  // (tests/itch_test.cpp checks the table against the enum).
  return Error::kUnknownType;
}

// ---------------------------------------------------------------------------
// BinaryFILE replay.

struct ReplayResult {
  Error error = Error::kOk;
  std::uint64_t offset = 0;    // on error: file offset of the failing length prefix; else bytes consumed
  std::uint64_t messages = 0;  // messages decoded and handed to the handler
  std::uint64_t unknown = 0;   // messages skipped for an unknown type byte
  bool end_of_session = false;  // a zero-length message was seen (spec: end of session)

  constexpr bool ok() const noexcept { return error == Error::kOk; }
};

// Replays a whole BinaryFILE held in memory: u16 big-endian length, then
// that many payload bytes, repeated. Calls handler for every known message
// in order.
//
//   - A zero-length message ends the session; any byte after it is
//     kTrailingBytes. A file that ends cleanly without one is accepted with
//     end_of_session == false (BinaryFILE: the session may be incomplete).
//   - A message of an unknown type is counted in `unknown` and skipped by its
//     length prefix. Nasdaq added "O" in 2023 without a version change, so a
//     future type must not stop a replay.
//   - Any other decode error stops the replay and is returned with the
//     offset of that message's length prefix. A known type with the wrong
//     length means the file or the parser is wrong; neither is safe to skip.
//
// Hot path.
template <class Handler>
inline ReplayResult replay(std::span<const std::byte> file, Handler&& handler) noexcept {
  ReplayResult r;
  const std::size_t n = file.size();
  std::size_t pos = 0;
  while (pos < n) {
    if (n - pos < 2) {
      r.error = Error::kTruncated;
      r.offset = pos;
      return r;
    }
    const std::size_t len = detail::load_be<std::uint16_t>(file.data() + pos);
    if (len == 0) {
      r.end_of_session = true;
      if (pos + 2 != n) {
        r.error = Error::kTrailingBytes;
        r.offset = pos + 2;
        return r;
      }
      pos += 2;
      break;
    }
    if (n - pos - 2 < len) {
      r.error = Error::kTruncated;
      r.offset = pos;
      return r;
    }
    const Error e = decode(file.subspan(pos + 2, len), handler);
    if (e == Error::kOk) {
      ++r.messages;
    } else if (e == Error::kUnknownType) {
      ++r.unknown;
    } else {
      r.error = e;
      r.offset = pos;
      return r;
    }
    pos += 2 + len;
  }
  r.offset = pos;
  return r;
}

}  // namespace lobwire::itch
