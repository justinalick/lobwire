// libFuzzer target for lobwire::itch::decode and replay.
//
// Checks, for every input (run under ASan+UBSan; the input is copied into a
// buffer of exactly its size so any read past the end is caught):
//   1. As one message: lobwire's decode and bbalouki/itchcpp agree wherever
//      their documented policies agree (reference/itch_itchcpp.hpp): same
//      fields when lobwire accepts; both reject an unknown type or a short
//      message. Where the policies differ (longer than the spec, bad Add
//      Order side) itchcpp must still produce exactly one message.
//   2. As a BinaryFILE: replay neither crashes nor reads out of bounds, the
//      handler runs exactly once per counted message, and a clean result
//      consumed the whole input.
//
// Seed corpus: fixtures/itch/messages.hex, one file per message (see
// .github/workflows/ci.yml, fuzz job).

#include <lobwire/itch/itch.hpp>

#include "itch_itchcpp.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace {

using namespace lobwire::itch;

struct One {
  std::size_t calls = 0;
  reference::AnyMessage last;
  template <class T>
  void operator()(const T& m) {
    ++calls;
    last = m;
  }
};

std::vector<std::byte> framed(std::span<const std::byte> msg) {
  std::vector<std::byte> f;
  f.push_back(static_cast<std::byte>(msg.size() >> 8));
  f.push_back(static_cast<std::byte>(msg.size() & 0xff));
  f.insert(f.end(), msg.begin(), msg.end());
  return f;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::unique_ptr<std::byte[]> exact(new std::byte[size == 0 ? 1 : size]);
  if (size != 0) std::memcpy(exact.get(), data, size);
  const std::span<const std::byte> in(exact.get(), size);

  // 1. One message against the reference. Inputs over the u16 frame limit
  //    cannot be framed for itchcpp; the replay check below still runs.
  if (size != 0 && size <= 0xffff) {
    One lw;
    const Error e = decode(in, lw);
    const reference::ItchcppResult ref = reference::parse_itchcpp(framed(in));
    if (ref.truncated) std::abort();
    const std::size_t want = kMessageLength[static_cast<unsigned char>(in[0])];
    switch (e) {
      case Error::kOk:
        if (lw.calls != 1 || ref.messages.size() != 1 || !(ref.messages[0] == lw.last)) std::abort();
        break;
      case Error::kUnknownType:
        if (lw.calls != 0 || !ref.messages.empty() || ref.unknown != 1) std::abort();
        break;
      case Error::kLengthMismatch:
        if (lw.calls != 0) std::abort();
        if (size < want && (!ref.messages.empty() || ref.malformed != 1)) std::abort();
        if (size > want && ref.messages.size() != 1) std::abort();
        break;
      case Error::kBadSide:
        if (lw.calls != 0 || ref.messages.size() != 1) std::abort();
        break;
      default:
        std::abort();
    }
  }

  // 2. The same bytes as a whole file.
  One all;
  const ReplayResult r = replay(in, all);
  if (all.calls != r.messages) std::abort();
  if (r.offset > size) std::abort();
  if (r.ok() && r.offset != size) std::abort();
  return 0;
}
