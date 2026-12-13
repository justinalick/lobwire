// Loads the committed synthetic Hyperliquid fixtures (fixtures/hyperliquid,
// produced by scripts/gen-hl-fixtures.py). Test and benchmark code only.

#pragma once

#include <lobwire/hl/messages.hpp>

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace lobwire::hl::testing {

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

// coins.txt: "<coin> <perp|spot> <szDecimals>" per line, '#' comments.
inline CoinTable load_coins(const std::string& path) {
  CoinTable t;
  for (const std::string& line : read_lines(path)) {
    if (line[0] == '#') continue;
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

}  // namespace lobwire::hl::testing
