// libFuzzer target for lobwire::binance::decode.
//
// Checks, for every input:
//   1. No crash, overread, or undefined behavior in either decoder (run under
//      ASan+UBSan). The input is copied into a buffer of exactly its size so
//      any read past the end is caught.
//   2. lobwire and the sbe-tool reference agree on acceptance, in both
//      directions (they implement the same contract), and on every field when
//      both accept.
//   3. An accepted input is consumed exactly.
//
// Seed corpus: fixtures/binance/frames.hex, one file per frame (see
// .github/workflows/ci.yml, fuzz job).

#include <lobwire/binance/sbe.hpp>

#include "binance_sbetool.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace {

using namespace lobwire::binance;

struct Out {
  std::vector<Trade> trades = std::vector<Trade>(1024);
  std::vector<Level> bids = std::vector<Level>(1024);
  std::vector<Level> asks = std::vector<Level>(1024);
  Message msg;
  Out() {
    msg.trade_buf = trades;
    msg.bid_buf = bids;
    msg.ask_buf = asks;
  }
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  static Out a;
  static Out b;
  const std::unique_ptr<std::byte[]> exact(new std::byte[size == 0 ? 1 : size]);
  if (size != 0) std::memcpy(exact.get(), data, size);
  const std::span<const std::byte> frame(exact.get(), size);

  const DecodeResult r = decode(frame, a.msg);
  const DecodeError e = reference::decode_sbetool(frame, b.msg);
  if (r.ok() != (e == DecodeError::kOk)) std::abort();
  if (!r.ok()) return 0;
  if (r.offset != size) std::abort();
  if (!same_message(a.msg, b.msg)) std::abort();
  return 0;
}
