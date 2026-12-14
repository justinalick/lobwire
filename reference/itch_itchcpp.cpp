// See itch_itchcpp.hpp.

#include "itch_itchcpp.hpp"

#include <itch/parser.hpp>

#include <array>
#include <cstring>
#include <exception>
#include <type_traits>

namespace lobwire::itch::reference {
namespace {

template <std::size_t N>
std::array<char, N> arr(const char (&a)[N]) {
  std::array<char, N> out;
  std::memcpy(out.data(), a, N);
  return out;
}

template <class M>
Common common(const M& m) {
  return Common{m.stock_locate, m.tracking_number, m.timestamp};
}

AnyMessage convert(const ::itch::SystemEventMessage& m) { return SystemEvent{common(m), m.event_code}; }
AnyMessage convert(const ::itch::StockDirectoryMessage& m) {
  return StockDirectory{common(m),          arr(m.stock),         m.market_category,
                        m.financial_status_indicator, m.round_lot_size, m.round_lots_only,
                        m.issue_classification, arr(m.issue_sub_type), m.authenticity,
                        m.short_sale_threshold_indicator, m.ipo_flag, m.luld_ref,
                        m.etp_flag,           m.etp_leverage_factor, m.inverse_indicator};
}
AnyMessage convert(const ::itch::StockTradingActionMessage& m) {
  return StockTradingAction{common(m), arr(m.stock), m.trading_state, m.reserved, arr(m.reason)};
}
AnyMessage convert(const ::itch::RegSHOMessage& m) {
  return RegShoRestriction{common(m), arr(m.stock), m.reg_sho_action};
}
AnyMessage convert(const ::itch::MarketParticipantPositionMessage& m) {
  return MarketParticipantPosition{common(m), arr(m.mpid), arr(m.stock), m.primary_market_maker,
                                   m.market_maker_mode, m.market_participant_state};
}
AnyMessage convert(const ::itch::MWCBDeclineLevelMessage& m) {
  return MwcbDeclineLevel{common(m), m.level1, m.level2, m.level3};
}
AnyMessage convert(const ::itch::MWCBStatusMessage& m) { return MwcbStatus{common(m), m.breached_level}; }
AnyMessage convert(const ::itch::IPOQuotingPeriodUpdateMessage& m) {
  return IpoQuotingPeriodUpdate{common(m), arr(m.stock), m.ipo_quotation_release_time,
                                m.ipo_quotation_release_qualifier, m.ipo_price};
}
AnyMessage convert(const ::itch::LULDAuctionCollarMessage& m) {
  return LuldAuctionCollar{common(m), arr(m.stock), m.auction_collar_reference_price,
                           m.upper_auction_collar_price, m.lower_auction_collar_price,
                           m.auction_collar_extension};
}
AnyMessage convert(const ::itch::OperationalHaltMessage& m) {
  return OperationalHalt{common(m), arr(m.stock), m.market_code, m.operational_halt_action};
}
AnyMessage convert(const ::itch::AddOrderMessage& m) {
  return AddOrder{common(m), m.order_reference_number, m.buy_sell_indicator, m.shares, arr(m.stock),
                  m.price};
}
AnyMessage convert(const ::itch::AddOrderMPIDAttributionMessage& m) {
  return AddOrderMpid{common(m), m.order_reference_number, m.buy_sell_indicator, m.shares,
                      arr(m.stock), m.price, arr(m.attribution)};
}
AnyMessage convert(const ::itch::OrderExecutedMessage& m) {
  return OrderExecuted{common(m), m.order_reference_number, m.executed_shares, m.match_number};
}
AnyMessage convert(const ::itch::OrderExecutedWithPriceMessage& m) {
  return OrderExecutedWithPrice{common(m), m.order_reference_number, m.executed_shares,
                                m.match_number, m.printable, m.execution_price};
}
AnyMessage convert(const ::itch::OrderCancelMessage& m) {
  return OrderCancel{common(m), m.order_reference_number, m.cancelled_shares};
}
AnyMessage convert(const ::itch::OrderDeleteMessage& m) {
  return OrderDelete{common(m), m.order_reference_number};
}
AnyMessage convert(const ::itch::OrderReplaceMessage& m) {
  return OrderReplace{common(m), m.original_order_reference_number, m.new_order_reference_number,
                      m.shares, m.price};
}
AnyMessage convert(const ::itch::NonCrossTradeMessage& m) {
  return Trade{common(m), m.order_reference_number, m.buy_sell_indicator, m.shares, arr(m.stock),
               m.price, m.match_number};
}
AnyMessage convert(const ::itch::CrossTradeMessage& m) {
  return CrossTrade{common(m), m.shares, arr(m.stock), m.cross_price, m.match_number, m.cross_type};
}
AnyMessage convert(const ::itch::BrokenTradeMessage& m) { return BrokenTrade{common(m), m.match_number}; }
AnyMessage convert(const ::itch::NOIIMessage& m) {
  return Noii{common(m), m.paired_shares, m.imbalance_shares, m.imbalance_direction, arr(m.stock),
              m.far_price, m.near_price, m.current_reference_price, m.cross_type,
              m.price_variation_indicator};
}
AnyMessage convert(const ::itch::RetailPriceImprovementIndicatorMessage& m) {
  return Rpii{common(m), arr(m.stock), m.interest_flag};
}
AnyMessage convert(const ::itch::DLCRMessage& m) {
  return DlcrPriceDiscovery{common(m), arr(m.stock), m.open_eligibility_status,
                            m.minimum_allowable_price, m.maximum_allowable_price,
                            m.near_execution_price, m.near_execution_time,
                            m.lower_price_range_collar, m.upper_price_range_collar};
}

}  // namespace

ItchcppResult parse_itchcpp(std::span<const std::byte> file) {
  ItchcppResult r;
  ::itch::Parser p;
  try {
    p.parse(file, [&](const ::itch::Message& m) {
      r.messages.push_back(std::visit([](const auto& x) { return convert(x); }, m));
    });
  } catch (const std::exception&) {
    r.truncated = true;  // itch::Parser throws on an incomplete trailing frame
  }
  r.unknown = p.unknown_message_count();
  r.malformed = p.malformed_message_count();
  return r;
}

}  // namespace lobwire::itch::reference
