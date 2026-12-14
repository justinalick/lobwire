// See binance_sbetool.hpp.

#include "binance_sbetool.hpp"

// Built twice (reference/CMakeLists.txt): normally, over the bounds-checked
// generated code, defining decode_sbetool; and with LOBWIRE_SBETOOL_UNCHECKED,
// over the SBE_NO_BOUNDS_CHECK build in its own namespace, defining
// decode_sbetool_unchecked.
#if defined(LOBWIRE_SBETOOL_UNCHECKED)
#include <lobwire_sbe_ref_nc/BestBidAskStreamEvent.h>
#include <lobwire_sbe_ref_nc/DepthDiffStreamEvent.h>
#include <lobwire_sbe_ref_nc/DepthSnapshotStreamEvent.h>
#include <lobwire_sbe_ref_nc/MessageHeader.h>
#include <lobwire_sbe_ref_nc/TradesStreamEvent.h>
#define LOBWIRE_SBE_GEN_NS lobwire_sbe_ref_nc
#define LOBWIRE_SBE_DECODE decode_sbetool_unchecked
#else
#include <lobwire_sbe_ref/BestBidAskStreamEvent.h>
#include <lobwire_sbe_ref/DepthDiffStreamEvent.h>
#include <lobwire_sbe_ref/DepthSnapshotStreamEvent.h>
#include <lobwire_sbe_ref/MessageHeader.h>
#include <lobwire_sbe_ref/TradesStreamEvent.h>
#define LOBWIRE_SBE_GEN_NS lobwire_sbe_ref
#define LOBWIRE_SBE_DECODE decode_sbetool
#endif

#include <exception>
#include <type_traits>

namespace lobwire::binance::reference {

namespace {

namespace gen = ::LOBWIRE_SBE_GEN_NS;

// Shared tail: the symbol, then the end of the frame.
template <typename Msg>
DecodeError finish(Msg& m, std::size_t len, Message& out) {
  const std::string_view s = m.getSymbolAsStringView();  // checks the length byte and data
  if (s.empty()) return DecodeError::kEmptySymbol;
  if (m.sbePosition() != len) return DecodeError::kTrailingBytes;
  out.symbol = s;
  return DecodeError::kOk;
}

template <typename Group>
DecodeError read_levels(Group& g, std::span<Level> buf, std::size_t& count) {
  if (g.sbeActingBlockLength() < Group::sbeBlockLength()) return DecodeError::kBlockLength;
  if (g.count() > buf.size()) return DecodeError::kTooManyEntries;
  std::size_t i = 0;
  while (g.hasNext()) {
    g.next();  // throws if the entry does not fit
    buf[i].price = g.price();
    buf[i].qty = g.qty();
    ++i;
  }
  count = i;
  return DecodeError::kOk;
}

DecodeError trades(char* buf, std::size_t len, std::uint64_t block, Message& out) {
  gen::TradesStreamEvent m;
  if (block < gen::TradesStreamEvent::sbeBlockLength()) return DecodeError::kBlockLength;
  m.wrapForDecode(buf, gen::MessageHeader::encodedLength(), block, kSchemaVersion, len);
  out.type = TemplateId::kTrades;
  out.event_time = m.eventTime();
  out.transact_time = m.transactTime();
  out.price_exponent = m.priceExponent();
  out.qty_exponent = m.qtyExponent();
  auto& g = m.trades();
  if (g.sbeActingBlockLength() < gen::TradesStreamEvent::Trades::sbeBlockLength()) return DecodeError::kBlockLength;
  if (g.count() > wire::kMaxNumInGroup) return DecodeError::kGroupCount;
  if (g.count() > out.trade_buf.size()) return DecodeError::kTooManyEntries;
  std::size_t i = 0;
  while (g.hasNext()) {
    g.next();
    const std::uint8_t maker = g.isBuyerMakerRaw();
    if (maker > 1) return DecodeError::kBadEnum;  // generated get() also accepts 255 (NULL_VALUE)
    Trade& t = out.trade_buf[i++];
    t.id = g.id();
    t.price = g.price();
    t.qty = g.qty();
    t.is_buyer_maker = maker == 1;
  }
  out.trade_count = i;
  return finish(m, len, out);
}

DecodeError best_bid_ask(char* buf, std::size_t len, std::uint64_t block, Message& out) {
  gen::BestBidAskStreamEvent m;
  if (block < gen::BestBidAskStreamEvent::sbeBlockLength()) return DecodeError::kBlockLength;
  m.wrapForDecode(buf, gen::MessageHeader::encodedLength(), block, kSchemaVersion, len);
  out.type = TemplateId::kBestBidAsk;
  out.event_time = m.eventTime();
  out.book_update_id = m.bookUpdateId();
  out.price_exponent = m.priceExponent();
  out.qty_exponent = m.qtyExponent();
  out.bid = {m.bidPrice(), m.bidQty()};
  out.ask = {m.askPrice(), m.askQty()};
  return finish(m, len, out);
}

template <typename Msg>
DecodeError depth(char* buf, std::size_t len, std::uint64_t block, Message& out) {
  Msg m;
  if (block < Msg::sbeBlockLength()) return DecodeError::kBlockLength;
  m.wrapForDecode(buf, gen::MessageHeader::encodedLength(), block, kSchemaVersion, len);
  out.event_time = m.eventTime();
  if constexpr (std::is_same_v<Msg, gen::DepthDiffStreamEvent>) {
    out.type = TemplateId::kDepthDiff;
    out.first_book_update_id = m.firstBookUpdateId();
    out.last_book_update_id = m.lastBookUpdateId();
  } else {
    out.type = TemplateId::kDepthSnapshot;
    out.book_update_id = m.bookUpdateId();
  }
  out.price_exponent = m.priceExponent();
  out.qty_exponent = m.qtyExponent();
  DecodeError e = read_levels(m.bids(), out.bid_buf, out.bid_count);
  if (e != DecodeError::kOk) return e;
  e = read_levels(m.asks(), out.ask_buf, out.ask_count);
  if (e != DecodeError::kOk) return e;
  return finish(m, len, out);
}

}  // namespace

DecodeError LOBWIRE_SBE_DECODE(std::span<const std::byte> frame, Message& out) noexcept {
  // The generated API takes char*; decoding never writes through it.
  char* buf = const_cast<char*>(reinterpret_cast<const char*>(frame.data()));
  const std::size_t len = frame.size();
  try {
    if (len < gen::MessageHeader::encodedLength()) return DecodeError::kTruncated;
    gen::MessageHeader h(buf, 0, len, kSchemaVersion);
    if (h.schemaId() != gen::MessageHeader::sbeSchemaId()) return DecodeError::kSchemaId;
    if (h.version() != gen::MessageHeader::sbeSchemaVersion()) return DecodeError::kSchemaVersion;
    switch (h.templateId()) {
      case gen::TradesStreamEvent::sbeTemplateId(): return trades(buf, len, h.blockLength(), out);
      case gen::BestBidAskStreamEvent::sbeTemplateId(): return best_bid_ask(buf, len, h.blockLength(), out);
      case gen::DepthSnapshotStreamEvent::sbeTemplateId():
        return depth<gen::DepthSnapshotStreamEvent>(buf, len, h.blockLength(), out);
      case gen::DepthDiffStreamEvent::sbeTemplateId():
        return depth<gen::DepthDiffStreamEvent>(buf, len, h.blockLength(), out);
      default: return DecodeError::kUnknownTemplate;
    }
  } catch (const std::exception&) {
    return DecodeError::kTruncated;
  }
}

}  // namespace lobwire::binance::reference
