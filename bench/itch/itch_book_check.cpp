// Final-book agreement of lobwire's Book and bbalouki/itchcpp's BookManager on
// a whole BinaryFILE, for user-downloaded Nasdaq sample files (ROADMAP v0.5:
// runs locally, never in CI).
//
// The file is read in chunks cut at message boundaries and fed to both books.
// At every chunk boundary the best bid and ask of every locate seen so far
// must agree; at the end every level of every side must agree, and lobwire's
// Book must have rejected no message. Output is PASS or FAIL with a reason:
// no counts, prices, or symbols, so the result can be published without
// redistributing anything derived from the file.
//
// Usage: lobwire_itch_book_check <file> [--max-bytes N]
//   LOBWIRE_ITCH_BOOK_ORDERS / LOBWIRE_ITCH_BOOK_LEVELS override the book's
//   capacity (default 4M orders, 2M levels). LOBWIRE_ITCH_CHUNK_BYTES sets
//   the chunk size (default 64 MiB), which is also how often best levels are
//   compared.
//
// A PASS also prints one timing line: mean ns per message (all message types)
// for lobwire's decode + Book::apply and for itchcpp's parse + BookManager.
// It is a rate, not a count, so it is publishable for a licensed sample.

#include "itch_book_itchcpp.hpp"

#include <lobwire/itch/book.hpp>
#include <lobwire/itch/itch.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

namespace li = lobwire::itch;

namespace {

std::uint32_t env_u32(const char* name, std::uint32_t fallback) {
  const char* v = std::getenv(name);
  return v != nullptr ? static_cast<std::uint32_t>(std::strtoul(v, nullptr, 10)) : fallback;
}

int fail(const char* why) {
  std::printf("book check FAIL: %s\n", why);
  return 3;
}

}  // namespace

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

  auto book = std::make_unique<li::Book>(li::BookCapacity{env_u32("LOBWIRE_ITCH_BOOK_ORDERS", 1u << 22),
                                                          env_u32("LOBWIRE_ITCH_BOOK_LEVELS", 1u << 21), 0});
  li::reference::ItchcppBooks ref;
  std::vector<bool> seen(li::Book::kLocates, false);

  const std::size_t kChunk = env_u32("LOBWIRE_ITCH_CHUNK_BYTES", 64u << 20);
  std::vector<std::byte> buf;
  std::vector<char> raw(kChunk);
  std::uint64_t read_total = 0;
  bool eof = false;
  using Clock = std::chrono::steady_clock;
  Clock::duration t_mine{}, t_ref{};
  std::uint64_t n_msgs = 0;
  while (!eof) {
    const std::uint64_t want = std::min<std::uint64_t>(kChunk, max_bytes - read_total);
    in.read(raw.data(), static_cast<std::streamsize>(want));
    const auto got = static_cast<std::size_t>(in.gcount());
    read_total += got;
    eof = got == 0 || read_total >= max_bytes;
    const auto* p = reinterpret_cast<const std::byte*>(raw.data());
    buf.insert(buf.end(), p, p + got);

    li::BookError err = li::BookError::kOk;
    const auto t0 = Clock::now();
    const li::ReplayResult r = li::replay(buf, [&](const auto& m) {
      ++n_msgs;
      const li::BookError e = book->apply(m);
      if (err == li::BookError::kOk) err = e;
      if constexpr (requires { m.c.stock_locate; }) seen[m.c.stock_locate] = true;
    });
    t_mine += Clock::now() - t0;
    if (!r.ok() && r.error != li::Error::kTruncated) return fail("lobwire's decoder rejected the file");
    if (r.unknown != 0) return fail("unknown message types in the file");
    if (err != li::BookError::kOk) {
      std::printf("book check FAIL: lobwire's book rejected a message: %s\n", li::to_string(err));
      return 3;
    }
    // Complete messages only; the end marker is left out (itchcpp reads it as padding).
    const std::size_t complete = r.end_of_session ? r.offset - 2 : r.offset;
    const auto t1 = Clock::now();
    ref.replay(std::span<const std::byte>(buf).first(complete));
    t_ref += Clock::now() - t1;
    for (std::size_t loc = 0; loc < seen.size(); ++loc) {
      if (!seen[loc]) continue;
      for (li::Side s : {li::Side::kBid, li::Side::kAsk}) {
        const auto mine = book->best(static_cast<std::uint16_t>(loc), s);
        const auto theirs = ref.depth(static_cast<std::uint16_t>(loc), s);
        const bool same = mine ? (!theirs.empty() && theirs.front() == *mine) : theirs.empty();
        if (!same) return fail("best levels differ from itchcpp's at a chunk boundary");
      }
    }
    buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(r.offset));
    if (r.end_of_session) break;
  }

  std::vector<li::LevelView> mine;
  for (std::size_t loc = 0; loc < seen.size(); ++loc) {
    if (!seen[loc]) continue;
    for (li::Side s : {li::Side::kBid, li::Side::kAsk}) {
      mine.clear();
      book->for_each_order(static_cast<std::uint16_t>(loc), s, [&](const li::LevelView& l, const li::OrderView&) {
        if (mine.empty() || mine.back().price != l.price) mine.push_back(l);
      });
      if (mine != ref.depth(static_cast<std::uint16_t>(loc), s)) return fail("final books differ from itchcpp's");
    }
  }
  std::printf("book check PASS: final books and every chunk's best levels agree with itchcpp; no book errors\n");
  if (n_msgs != 0) {
    const auto per = [&](Clock::duration d) {
      return std::chrono::duration<double, std::nano>(d).count() / static_cast<double>(n_msgs);
    };
    std::printf("timing: mean ns per message (all types): lobwire decode+book %.1f, itchcpp parse+book %.1f\n",
                per(t_mine), per(t_ref));
  }
  return 0;
}
