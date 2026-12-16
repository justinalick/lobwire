// Throughput: lobwire's ITCH 5.0 replay versus bbalouki/itchcpp v1.6.4
// (eager parser and zero-copy overlay) on the same BinaryFILE bytes in the
// same memory.
//
// Corpus: LOBWIRE_ITCH_FILE=<path> names a BinaryFILE, either a large
// synthetic file from scripts/gen-itch-fixtures.py --binaryfile or a prefix
// of a Nasdaq sample file the user downloaded (scripts/fetch-itch-sample.sh;
// never committed). LOBWIRE_ITCH_MAX_BYTES caps how much is read (default
// 1 GiB); the corpus is trimmed to the last complete message. Without the
// variable, the committed fixtures (1,583 messages) are used.
//
// Before any timing, both parsers replay the corpus and must deliver the
// same number of messages; the run aborts otherwise. (The field-by-field
// check on a real file is lobwire_itch_check.)
//
// Workloads. What a handler reads decides what a parser must decode, and
// lobwire's handler is inlined, so dead fields can vanish. Two workloads keep
// that explicit:
//   - All: every field of every message is materialized: the handler's
//     argument escapes (its address is made observable and memory is
//     clobbered), so every store to it must happen. Overlay is not run here:
//     its point is not decoding. Until 2026-12-16 this copied the struct or
//     variant into a local first; that copy reads freshly written narrow
//     fields back with wide loads, stalls on failed store forwarding, and
//     swung per-type ratios by up to 4x either way (docs/v0.4-results.md,
//     Finding 6).
//   - Book: only what a book needs: for A, F, E, C, X, D, U the order refs,
//     side, shares, and price are read and folded into a checksum; every
//     other message is framed and dispatched but not read. This is the
//     comparison that matters for v0.5. All three parsers run it.
// Per-type rows run the All workload on a corpus holding only that type.
//
// itchcpp's eager parser calls a std::function with a std::variant; its
// overlay calls a std::function with a view. That indirect call per message
// is part of its design and is measured, not removed.
//
// One iteration replays the whole (sub)corpus once. bytes_per_second counts
// file bytes including length prefixes; items_per_second counts messages.
//
// For an A/B valid under the repository's rules, run with
// --benchmark_repetitions=N --benchmark_enable_random_interleaving=true.

#include <lobwire/itch/itch.hpp>

#include <itch/overlay.hpp>
#include <itch/parser.hpp>

#include "support/itch_fixtures.hpp"

#include <benchmark/benchmark.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

namespace {

namespace li = lobwire::itch;
namespace fx = lobwire::itch::fixtures;

struct Corpus {
  std::string name;
  std::vector<std::byte> bytes;
  std::uint64_t messages = 0;
};

Corpus load_corpus() {
  Corpus c;
  const char* path = std::getenv("LOBWIRE_ITCH_FILE");
  if (path == nullptr || *path == '\0') {
    c.name = "fixtures/itch (synthetic)";
    c.bytes = fx::to_binaryfile(fx::load_messages(LOBWIRE_FIXTURE_DIR "/itch"), false);
  } else {
    std::uint64_t cap = 1ull << 30;
    if (const char* m = std::getenv("LOBWIRE_ITCH_MAX_BYTES")) cap = std::strtoull(m, nullptr, 10);
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      std::fprintf(stderr, "cannot open %s\n", path);
      std::exit(2);
    }
    c.bytes.resize(cap);
    in.read(reinterpret_cast<char*>(c.bytes.data()), static_cast<std::streamsize>(cap));
    c.bytes.resize(static_cast<std::size_t>(in.gcount()));
    c.name = path;
  }
  const li::ReplayResult r = li::replay(c.bytes, [](const auto&) noexcept {});
  if (!r.ok() && r.error != li::Error::kTruncated) {
    std::fprintf(stderr, "corpus rejected at %llu: %s\n", static_cast<unsigned long long>(r.offset),
                 li::to_string(r.error));
    std::exit(2);
  }
  // Trim a cut tail, and the end marker (itchcpp reads it as padding).
  c.bytes.resize(r.end_of_session ? r.offset - 2 : r.offset);
  c.messages = r.messages;
  if (r.unknown != 0) {
    std::fprintf(stderr, "corpus has %llu unknown-type messages; refusing\n",
                 static_cast<unsigned long long>(r.unknown));
    std::exit(2);
  }
  return c;
}

const Corpus& corpus() {
  static const Corpus c = load_corpus();
  return c;
}

// --- Book workload, shared fold -------------------------------------------

inline std::uint64_t fold(std::uint64_t acc, std::uint64_t v) noexcept {
  return (acc ^ v) * 0x9E3779B97F4A7C15ull;
}

struct LobwireBook {
  std::uint64_t acc = 0;
  void operator()(const li::AddOrder& m) noexcept {
    acc = fold(fold(fold(fold(acc, m.order_ref), static_cast<std::uint8_t>(m.side)), m.shares), m.price);
  }
  void operator()(const li::AddOrderMpid& m) noexcept {
    acc = fold(fold(fold(fold(acc, m.order_ref), static_cast<std::uint8_t>(m.side)), m.shares), m.price);
  }
  void operator()(const li::OrderExecuted& m) noexcept { acc = fold(fold(acc, m.order_ref), m.executed_shares); }
  void operator()(const li::OrderExecutedWithPrice& m) noexcept {
    acc = fold(fold(acc, m.order_ref), m.executed_shares);
  }
  void operator()(const li::OrderCancel& m) noexcept { acc = fold(fold(acc, m.order_ref), m.cancelled_shares); }
  void operator()(const li::OrderDelete& m) noexcept { acc = fold(acc, m.order_ref); }
  void operator()(const li::OrderReplace& m) noexcept {
    acc = fold(fold(fold(fold(acc, m.original_order_ref), m.new_order_ref), m.shares), m.price);
  }
  template <class T>
  void operator()(const T&) noexcept {}
};

struct ItchcppBook {
  std::uint64_t acc = 0;
  void operator()(const ::itch::AddOrderMessage& m) noexcept {
    acc = fold(fold(fold(fold(acc, m.order_reference_number), static_cast<std::uint8_t>(m.buy_sell_indicator)),
                    m.shares),
               m.price);
  }
  void operator()(const ::itch::AddOrderMPIDAttributionMessage& m) noexcept {
    acc = fold(fold(fold(fold(acc, m.order_reference_number), static_cast<std::uint8_t>(m.buy_sell_indicator)),
                    m.shares),
               m.price);
  }
  void operator()(const ::itch::OrderExecutedMessage& m) noexcept {
    acc = fold(fold(acc, m.order_reference_number), m.executed_shares);
  }
  void operator()(const ::itch::OrderExecutedWithPriceMessage& m) noexcept {
    acc = fold(fold(acc, m.order_reference_number), m.executed_shares);
  }
  void operator()(const ::itch::OrderCancelMessage& m) noexcept {
    acc = fold(fold(acc, m.order_reference_number), m.cancelled_shares);
  }
  void operator()(const ::itch::OrderDeleteMessage& m) noexcept { acc = fold(acc, m.order_reference_number); }
  void operator()(const ::itch::OrderReplaceMessage& m) noexcept {
    acc = fold(fold(fold(fold(acc, m.original_order_reference_number), m.new_order_reference_number), m.shares),
               m.price);
  }
  template <class T>
  void operator()(const T&) noexcept {}
};

std::uint64_t overlay_book(std::uint64_t acc, const ::itch::overlay::MessageView& v) noexcept {
  namespace ov = ::itch::overlay;
  switch (v.type()) {
    case 'A':
    case 'F': {
      const ov::AddOrderView a{v.data(), v.size()};
      return fold(fold(fold(fold(acc, a.order_reference_number()), static_cast<std::uint8_t>(a.buy_sell_indicator())),
                       a.shares()),
                  a.price());
    }
    case 'E': {
      const ov::OrderExecutedView e{v.data(), v.size()};
      return fold(fold(acc, e.order_reference_number()), e.executed_shares());
    }
    case 'C': {
      const ov::OrderExecutedWithPriceView e{v.data(), v.size()};
      return fold(fold(acc, e.order_reference_number()), e.executed_shares());
    }
    case 'X': {
      const ov::OrderCancelView x{v.data(), v.size()};
      return fold(fold(acc, x.order_reference_number()), x.cancelled_shares());
    }
    case 'D': {
      const ov::OrderDeleteView d{v.data(), v.size()};
      return fold(acc, d.order_reference_number());
    }
    case 'U': {
      const ov::OrderReplaceView u{v.data(), v.size()};
      return fold(fold(fold(fold(acc, u.original_order_reference_number()), u.new_order_reference_number()),
                       u.shares()),
                  u.price());
    }
    default:
      return acc;
  }
}

// --- Benchmarks ------------------------------------------------------------

// The same escape for both parsers. Not benchmark::DoNotOptimize(const T&),
// which is deprecated, and not a copy (see the header comment).
template <class T>
inline void escape(const T& x) noexcept {
  const void* p = &x;
  benchmark::DoNotOptimize(p);  // "+r,m"(p) with a memory clobber
}

void finish(benchmark::State& state, const Corpus& c) {
  state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations() * c.messages));
  state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations() * c.bytes.size()));
}

void BM_LobwireAll(benchmark::State& state, const Corpus* c) {
  for (auto _ : state) {
    const li::ReplayResult r = li::replay(c->bytes, [](const auto& m) { escape(m); });
    if (r.messages != c->messages) state.SkipWithError("lobwire message count changed");
  }
  finish(state, *c);
}

void BM_ItchcppAll(benchmark::State& state, const Corpus* c) {
  ::itch::Parser p;
  std::uint64_t n = 0;
  const ::itch::MessageCallback cb = [&n](const ::itch::Message& m) {
    escape(m);
    ++n;
  };
  for (auto _ : state) {
    n = 0;
    p.parse(std::span<const std::byte>(c->bytes), cb);
    if (n != c->messages) state.SkipWithError("itchcpp message count differs");
  }
  finish(state, *c);
}

void BM_LobwireBook(benchmark::State& state, const Corpus* c) {
  for (auto _ : state) {
    LobwireBook h;
    li::replay(c->bytes, h);
    benchmark::DoNotOptimize(h.acc);
  }
  finish(state, *c);
}

void BM_ItchcppBook(benchmark::State& state, const Corpus* c) {
  ::itch::Parser p;
  ItchcppBook h;
  const ::itch::MessageCallback cb = [&h](const ::itch::Message& m) { std::visit(h, m); };
  for (auto _ : state) {
    h.acc = 0;
    p.parse(std::span<const std::byte>(c->bytes), cb);
    benchmark::DoNotOptimize(h.acc);
  }
  finish(state, *c);
}

void BM_OverlayBook(benchmark::State& state, const Corpus* c) {
  std::uint64_t acc = 0;
  const ::itch::overlay::ViewCallback cb = [&acc](const ::itch::overlay::MessageView& v) {
    acc = overlay_book(acc, v);
  };
  for (auto _ : state) {
    acc = 0;
    const std::uint64_t n = ::itch::overlay::for_each_message(std::span<const std::byte>(c->bytes), cb);
    if (n != c->messages) state.SkipWithError("overlay message count differs");
    benchmark::DoNotOptimize(acc);
  }
  finish(state, *c);
}

// Sub-corpora holding one message type each, in corpus order.
std::vector<Corpus> per_type(const Corpus& all) {
  std::array<Corpus, 256> by{};
  std::size_t pos = 0;
  while (pos + 2 <= all.bytes.size()) {
    const std::size_t len = (std::to_integer<std::size_t>(all.bytes[pos]) << 8) |
                            std::to_integer<std::size_t>(all.bytes[pos + 1]);
    const auto t = std::to_integer<unsigned char>(all.bytes[pos + 2]);
    Corpus& c = by[t];
    c.bytes.insert(c.bytes.end(), all.bytes.begin() + static_cast<std::ptrdiff_t>(pos),
                   all.bytes.begin() + static_cast<std::ptrdiff_t>(pos + 2 + len));
    ++c.messages;
    pos += 2 + len;
  }
  std::vector<Corpus> out;
  for (std::size_t t = 0; t < by.size(); ++t) {
    if (by[t].messages == 0) continue;
    by[t].name = std::string(1, static_cast<char>(t));
    out.push_back(std::move(by[t]));
  }
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  const Corpus& all = corpus();
  {
    ::itch::Parser p;
    std::uint64_t n = 0;
    p.parse(std::span<const std::byte>(all.bytes), [&n](const ::itch::Message&) { ++n; });
    if (n != all.messages || p.unknown_message_count() != 0 || p.malformed_message_count() != 0) {
      std::fprintf(stderr, "itchcpp delivered %llu messages, lobwire %llu: aborting\n",
                   static_cast<unsigned long long>(n), static_cast<unsigned long long>(all.messages));
      return 2;
    }
  }
  std::printf("corpus: %s, %llu messages, %zu bytes\n", all.name.c_str(),
              static_cast<unsigned long long>(all.messages), all.bytes.size());
  std::printf("baseline: bbalouki/itchcpp v1.6.4 (23f8828), eager Parser and overlay\n");

  static const std::vector<Corpus> types = per_type(all);
  benchmark::RegisterBenchmark("BM_LobwireAll/all", BM_LobwireAll, &all);
  benchmark::RegisterBenchmark("BM_ItchcppAll/all", BM_ItchcppAll, &all);
  benchmark::RegisterBenchmark("BM_LobwireBook/all", BM_LobwireBook, &all);
  benchmark::RegisterBenchmark("BM_ItchcppBook/all", BM_ItchcppBook, &all);
  benchmark::RegisterBenchmark("BM_OverlayBook/all", BM_OverlayBook, &all);
  for (const Corpus& c : types) {
    benchmark::RegisterBenchmark(("BM_LobwireAll/" + c.name).c_str(), BM_LobwireAll, &c);
    benchmark::RegisterBenchmark(("BM_ItchcppAll/" + c.name).c_str(), BM_ItchcppAll, &c);
  }
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();
  return 0;
}
