// Loads a Hyperliquid frame corpus for benchmarks and checks: either the
// committed synthetic fixtures or a local recording made by
// scripts/hl-record.py (a directory with messages.jsonl and coins.txt).
// Not hot path.

#pragma once

#include <lobwire/hl/messages.hpp>

#include <simdjson.h>

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace lobwire::hl::bench {

// Directory from LOBWIRE_HL_CORPUS, else the committed fixtures.
inline std::string corpus_dir() {
  const char* env = std::getenv("LOBWIRE_HL_CORPUS");
  return env != nullptr && *env != '\0' ? std::string(env) : std::string(LOBWIRE_FIXTURE_DIR "/hyperliquid");
}

inline CoinTable load_coins(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  CoinTable t;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream ss(line);
    std::string coin, market;
    unsigned sz = 0;
    ss >> coin >> market >> sz;
    Scale s;
    const bool ok = market == "perp" ? perp_scale(sz, s) : spot_scale(sz, s);
    if (!ok || !t.add(coin, s)) throw std::runtime_error("bad coin line: " + line);
  }
  return t;
}

// All frames in one buffer, each followed by SIMDJSON_PADDING zero bytes so
// both parsers read the same memory and simdjson's padding rule holds.
struct Corpus {
  std::string dir;
  CoinTable coins;
  std::string storage;
  std::vector<std::pair<std::size_t, std::size_t>> spans;  // offset, length

  std::size_t size() const { return spans.size(); }
  std::string_view frame(std::size_t i) const { return {storage.data() + spans[i].first, spans[i].second}; }
  simdjson::padded_string_view padded(std::size_t i) const {
    return simdjson::padded_string_view(storage.data() + spans[i].first, spans[i].second,
                                        spans[i].second + simdjson::SIMDJSON_PADDING);
  }
};

// True if both messages hold the same parsed content.
inline bool same_message(const Message& a, const Message& b) {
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

inline Corpus load_corpus(const std::string& dir) {
  Corpus c;
  c.dir = dir;
  c.coins = load_coins(dir + "/coins.txt");
  std::ifstream in(dir + "/messages.jsonl");
  if (!in) throw std::runtime_error("cannot open " + dir + "/messages.jsonl");
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    c.spans.emplace_back(c.storage.size(), line.size());
    c.storage += line;
    c.storage.append(simdjson::SIMDJSON_PADDING, '\0');
  }
  return c;
}

}  // namespace lobwire::hl::bench
