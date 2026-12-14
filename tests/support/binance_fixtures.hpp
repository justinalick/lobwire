// Loads the committed synthetic Binance SBE fixtures (fixtures/binance,
// produced by scripts/gen-binance-fixtures.py) and builds expected Messages
// from expected.txt. Test, fuzz, and benchmark code only; not hot path.

#pragma once

#include <lobwire/binance/sbe.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace lobwire::binance::fixtures {

using Frame = std::vector<std::byte>;

inline Frame from_hex(const std::string& hex) {
  if (hex.size() % 2 != 0) throw std::runtime_error("odd-length hex line");
  Frame out(hex.size() / 2);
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

// frames.hex: one frame per line, lowercase hex.
inline std::vector<Frame> load_frames(const std::string& path) {
  std::vector<Frame> out;
  for (const std::string& line : read_lines(path)) out.push_back(from_hex(line));
  return out;
}

// One expected.txt line with storage for its groups. msg points into the
// owned members, so an Expected must not be copied or moved once parsed.
struct Expected {
  std::string symbol;
  std::vector<Trade> trades;
  std::vector<Level> bids;
  std::vector<Level> asks;
  Message msg;
};

// Formats (whitespace separated; see scripts/gen-binance-fixtures.py):
//   trade   SYM event transact pexp qexp n (id price qty maker)*n
//   bbo     SYM event update pexp qexp bidpx bidqty askpx askqty
//   depth20 SYM event update pexp qexp nb (px qty)*nb na (px qty)*na
//   depth   SYM event first last pexp qexp nb (px qty)*nb na (px qty)*na
inline void parse_expected(const std::string& line, Expected& e) {
  std::istringstream ss(line);
  std::string kind;
  int pexp = 0, qexp = 0;
  Message& m = e.msg;
  ss >> kind >> e.symbol >> m.event_time;
  auto levels = [&ss](std::vector<Level>& v) {
    std::size_t n = 0;
    ss >> n;
    v.resize(n);
    for (Level& l : v) ss >> l.price >> l.qty;
  };
  if (kind == "trade") {
    m.type = TemplateId::kTrades;
    std::size_t n = 0;
    ss >> m.transact_time >> pexp >> qexp >> n;
    e.trades.resize(n);
    for (Trade& t : e.trades) {
      int maker = 0;
      ss >> t.id >> t.price >> t.qty >> maker;
      t.is_buyer_maker = maker != 0;
    }
  } else if (kind == "bbo") {
    m.type = TemplateId::kBestBidAsk;
    ss >> m.book_update_id >> pexp >> qexp >> m.bid.price >> m.bid.qty >> m.ask.price >> m.ask.qty;
  } else if (kind == "depth20") {
    m.type = TemplateId::kDepthSnapshot;
    ss >> m.book_update_id >> pexp >> qexp;
    levels(e.bids);
    levels(e.asks);
  } else if (kind == "depth") {
    m.type = TemplateId::kDepthDiff;
    ss >> m.first_book_update_id >> m.last_book_update_id >> pexp >> qexp;
    levels(e.bids);
    levels(e.asks);
  } else {
    throw std::runtime_error("unknown expected kind: " + kind);
  }
  if (!ss) throw std::runtime_error("bad expected line: " + line);
  m.price_exponent = static_cast<std::int8_t>(pexp);
  m.qty_exponent = static_cast<std::int8_t>(qexp);
  m.symbol = e.symbol;
  m.trade_buf = e.trades;
  m.trade_count = e.trades.size();
  m.bid_buf = e.bids;
  m.ask_buf = e.asks;
  m.bid_count = e.bids.size();
  m.ask_count = e.asks.size();
}

// A deque, not a vector: elements are never moved, so each Message's views
// into its own Expected stay valid.
inline std::deque<Expected> load_expected(const std::string& path) {
  std::deque<Expected> out;
  for (const std::string& line : read_lines(path)) parse_expected(line, out.emplace_back());
  return out;
}

// Owns caller buffers for decoding, sized well past anything in the fixtures.
struct Output {
  std::vector<Trade> trades = std::vector<Trade>(4096);
  std::vector<Level> bids = std::vector<Level>(4096);
  std::vector<Level> asks = std::vector<Level>(4096);
  Message msg;

  Output() { attach(); }
  Output(const Output&) = delete;
  Output& operator=(const Output&) = delete;
  void attach() {
    msg.trade_buf = trades;
    msg.bid_buf = bids;
    msg.ask_buf = asks;
  }
};

}  // namespace lobwire::binance::fixtures
