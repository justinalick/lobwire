// Field-by-field agreement of lobwire and bbalouki/itchcpp on a whole
// BinaryFILE, for user-downloaded Nasdaq sample files (ROADMAP v0.4: runs
// locally, never in CI, and prints counts only, never message content).
//
// The file is read in chunks cut at message boundaries; each chunk is parsed
// by both into lobwire structs (reference/itch_itchcpp.hpp) and compared.
// Exit status 0 means every message agreed.
//
// Usage: lobwire_itch_check <file> [--max-bytes N]

#include "itch_itchcpp.hpp"

#include <lobwire/itch/itch.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <type_traits>
#include <algorithm>
#include <variant>
#include <vector>

namespace li = lobwire::itch;

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <binaryfile> [--max-bytes N]\n", argv[0]);
    return 1;
  }
  std::uint64_t max_bytes = UINT64_MAX;
  if (argc == 4 && std::string(argv[2]) == "--max-bytes") max_bytes = std::strtoull(argv[3], nullptr, 10);
  std::ifstream in(argv[1], std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "cannot open %s\n", argv[1]);
    return 1;
  }

  constexpr std::size_t kChunk = 64u << 20;
  std::vector<std::byte> buf;
  std::vector<char> raw(kChunk);
  std::uint64_t read_total = 0;
  std::uint64_t checked = 0;
  std::uint64_t file_offset = 0;
  std::array<std::uint64_t, 256> by_type{};
  bool eof = false;
  bool end_of_session = false;

  while (!eof) {
    const std::uint64_t want = std::min<std::uint64_t>(kChunk, max_bytes - read_total);
    in.read(raw.data(), static_cast<std::streamsize>(want));
    const auto got = static_cast<std::size_t>(in.gcount());
    read_total += got;
    eof = got == 0 || read_total >= max_bytes;
    const auto* p = reinterpret_cast<const std::byte*>(raw.data());
    buf.insert(buf.end(), p, p + got);

    std::vector<li::reference::AnyMessage> mine;
    const li::ReplayResult r = li::replay(buf, [&](const auto& m) {
      mine.emplace_back(m);
      ++by_type[static_cast<unsigned char>(std::remove_cvref_t<decltype(m)>::kType)];
    });
    if (!r.ok() && r.error != li::Error::kTruncated) {
      std::fprintf(stderr, "lobwire rejected the file at byte %llu: %s\n",
                   static_cast<unsigned long long>(file_offset + r.offset), li::to_string(r.error));
      return 2;
    }
    if (r.unknown != 0) {
      std::fprintf(stderr, "%llu unknown-type messages near byte %llu\n", static_cast<unsigned long long>(r.unknown),
                   static_cast<unsigned long long>(file_offset));
      return 2;
    }
    end_of_session = end_of_session || r.end_of_session;
    // Complete messages only; the end marker is left out (itchcpp reads it as padding).
    const std::size_t complete = r.end_of_session ? r.offset - 2 : r.offset;
    const li::reference::ItchcppResult ref =
        li::reference::parse_itchcpp(std::span<const std::byte>(buf).first(complete));
    if (ref.truncated || ref.malformed != 0 || ref.unknown != 0 || ref.messages.size() != mine.size()) {
      std::fprintf(stderr, "count mismatch near byte %llu: lobwire %zu, itchcpp %zu\n",
                   static_cast<unsigned long long>(file_offset), mine.size(), ref.messages.size());
      return 3;
    }
    for (std::size_t i = 0; i < mine.size(); ++i) {
      if (!(mine[i] == ref.messages[i])) {
        std::fprintf(stderr, "field mismatch at message %llu (type %c)\n",
                     static_cast<unsigned long long>(checked + i),
                     static_cast<char>(std::visit([](const auto& m) { return static_cast<char>(m.kType); }, mine[i])));
        return 3;
      }
    }
    checked += mine.size();
    buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(r.offset));
    file_offset += r.offset;
    if (r.end_of_session) break;
  }

  std::printf("agreed on %llu messages (%llu bytes read, %zu left over as a cut tail)%s\n",
              static_cast<unsigned long long>(checked), static_cast<unsigned long long>(read_total), buf.size(),
              end_of_session ? ", end of session seen" : "");
  std::printf("by type:");
  for (std::size_t t = 0; t < by_type.size(); ++t) {
    if (by_type[t] != 0) std::printf(" %c=%llu", static_cast<char>(t), static_cast<unsigned long long>(by_type[t]));
  }
  std::printf("\n");
  return 0;
}
