// Loads the committed synthetic ITCH 5.0 fixtures (fixtures/itch, produced
// by scripts/gen-itch-fixtures.py) and formats decoded messages in the
// generator's expected.txt format. Test, fuzz, and benchmark code only; not
// hot path.

#pragma once

#include <lobwire/itch/itch.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace lobwire::itch::fixtures {

using Bytes = std::vector<std::byte>;

inline Bytes from_hex(const std::string& hex) {
  if (hex.size() % 2 != 0) throw std::runtime_error("odd-length hex line");
  Bytes out(hex.size() / 2);
  for (std::size_t i = 0; i < out.size(); ++i) {
    out[i] = static_cast<std::byte>(std::stoul(hex.substr(2 * i, 2), nullptr, 16));
  }
  return out;
}

inline std::vector<std::string> read_lines(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  std::vector<std::string> out;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty()) out.push_back(line);
  }
  return out;
}

inline std::vector<Bytes> load_messages(const std::string& dir) {
  std::vector<Bytes> out;
  for (const std::string& line : read_lines(dir + "/messages.hex")) out.push_back(from_hex(line));
  return out;
}

inline std::vector<std::string> load_expected(const std::string& dir) {
  return read_lines(dir + "/expected.txt");
}

// Frames messages as a BinaryFILE: u16 big-endian length before each, and
// the zero-length end-of-session marker if end_marker.
inline Bytes to_binaryfile(const std::vector<Bytes>& msgs, bool end_marker = true) {
  Bytes out;
  for (const Bytes& m : msgs) {
    out.push_back(static_cast<std::byte>(m.size() >> 8));
    out.push_back(static_cast<std::byte>(m.size() & 0xff));
    out.insert(out.end(), m.begin(), m.end());
  }
  if (end_marker) {
    out.push_back(std::byte{0});
    out.push_back(std::byte{0});
  }
  return out;
}

// expected.txt format (scripts/gen-itch-fixtures.py, expected_line): the
// type, then every field after it in wire order, space separated; integers
// in decimal, alpha fields raw in square brackets.
class Formatter {
 public:
  std::string line;

  template <class T>
  void operator()(const T& m) {
    line.assign(1, static_cast<char>(T::kType));
    num(m.c.stock_locate);
    num(m.c.tracking_number);
    num(m.c.timestamp);
    body(m);
  }

 private:
  void num(std::uint64_t v) { line += ' ' + std::to_string(v); }
  void ch(char c) {
    line += " [";
    line += c;
    line += ']';
  }
  template <std::size_t N>
  void alpha(const std::array<char, N>& a) {
    line += " [";
    line.append(a.data(), N);
    line += ']';
  }

  void body(const SystemEvent& m) { ch(m.event_code); }
  void body(const StockDirectory& m) {
    alpha(m.stock);
    ch(m.market_category);
    ch(m.financial_status);
    num(m.round_lot_size);
    ch(m.round_lots_only);
    ch(m.issue_classification);
    alpha(m.issue_subtype);
    ch(m.authenticity);
    ch(m.short_sale_threshold);
    ch(m.ipo_flag);
    ch(m.luld_tier);
    ch(m.etp_flag);
    num(m.etp_leverage_factor);
    ch(m.inverse);
  }
  void body(const StockTradingAction& m) {
    alpha(m.stock);
    ch(m.trading_state);
    ch(m.reserved);
    alpha(m.reason);
  }
  void body(const RegShoRestriction& m) {
    alpha(m.stock);
    ch(m.reg_sho_action);
  }
  void body(const MarketParticipantPosition& m) {
    alpha(m.mpid);
    alpha(m.stock);
    ch(m.primary_market_maker);
    ch(m.market_maker_mode);
    ch(m.participant_state);
  }
  void body(const MwcbDeclineLevel& m) {
    num(m.level1);
    num(m.level2);
    num(m.level3);
  }
  void body(const MwcbStatus& m) { ch(m.breached_level); }
  void body(const IpoQuotingPeriodUpdate& m) {
    alpha(m.stock);
    num(m.release_time);
    ch(m.release_qualifier);
    num(m.ipo_price);
  }
  void body(const LuldAuctionCollar& m) {
    alpha(m.stock);
    num(m.reference_price);
    num(m.upper_price);
    num(m.lower_price);
    num(m.extension);
  }
  void body(const OperationalHalt& m) {
    alpha(m.stock);
    ch(m.market_code);
    ch(m.halt_action);
  }
  void body(const AddOrder& m) {
    num(m.order_ref);
    ch(m.side);
    num(m.shares);
    alpha(m.stock);
    num(m.price);
  }
  void body(const AddOrderMpid& m) {
    num(m.order_ref);
    ch(m.side);
    num(m.shares);
    alpha(m.stock);
    num(m.price);
    alpha(m.attribution);
  }
  void body(const OrderExecuted& m) {
    num(m.order_ref);
    num(m.executed_shares);
    num(m.match_number);
  }
  void body(const OrderExecutedWithPrice& m) {
    num(m.order_ref);
    num(m.executed_shares);
    num(m.match_number);
    ch(m.printable);
    num(m.execution_price);
  }
  void body(const OrderCancel& m) {
    num(m.order_ref);
    num(m.cancelled_shares);
  }
  void body(const OrderDelete& m) { num(m.order_ref); }
  void body(const OrderReplace& m) {
    num(m.original_order_ref);
    num(m.new_order_ref);
    num(m.shares);
    num(m.price);
  }
  void body(const Trade& m) {
    num(m.order_ref);
    ch(m.side);
    num(m.shares);
    alpha(m.stock);
    num(m.price);
    num(m.match_number);
  }
  void body(const CrossTrade& m) {
    num(m.shares);
    alpha(m.stock);
    num(m.cross_price);
    num(m.match_number);
    ch(m.cross_type);
  }
  void body(const BrokenTrade& m) { num(m.match_number); }
  void body(const Noii& m) {
    num(m.paired_shares);
    num(m.imbalance_shares);
    ch(m.imbalance_direction);
    alpha(m.stock);
    num(m.far_price);
    num(m.near_price);
    num(m.current_reference_price);
    ch(m.cross_type);
    ch(m.price_variation);
  }
  void body(const Rpii& m) {
    alpha(m.stock);
    ch(m.interest_flag);
  }
  void body(const DlcrPriceDiscovery& m) {
    alpha(m.stock);
    ch(m.open_eligibility);
    num(m.min_price);
    num(m.max_price);
    num(m.near_execution_price);
    num(m.near_execution_time);
    num(m.lower_collar);
    num(m.upper_collar);
  }
};

}  // namespace lobwire::itch::fixtures
