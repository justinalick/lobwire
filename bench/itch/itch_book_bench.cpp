// Throughput: lobwire's ITCH book (include/lobwire/itch/book.hpp) versus
// bbalouki/itchcpp v1.6.4's BookManager on the same BinaryFILE bytes.
//
// Corpus: LOBWIRE_ITCH_FILE=<path> (a synthetic file from
// scripts/gen-itch-fixtures.py --binaryfile, or a user-downloaded Nasdaq
// sample prefix, never committed); LOBWIRE_ITCH_MAX_BYTES caps the read
// (default 1 GiB). Without it, the committed fixtures.
//
// Before any timing both books replay the corpus once and every level of
// every touched locate must agree; the run aborts otherwise. Only "books
// agree" is printed, never book content.
//
// Rows. Every iteration builds a fresh book (a book holds state), and every
// row says whether that build is timed:
//   - File/*: BinaryFILE bytes to book. lobwire: replay() + Book::apply.
//     itchcpp: Parser::parse + BookManager::process. Both include each
//     library's own decode, so these are the end-to-end rows.
//   - Decoded/*: the order messages (A F E C X D U) decoded beforehand into a
//     vector, then applied. Book cost alone, plus one variant dispatch per
//     message on both sides.
//   - lobwire's Book preallocates for a capacity (here: the corpus's peak
//     live orders, levels and level-array slots, measured in the pre-check,
//     plus 1/8). Its
//     construction touches all of that memory, so rows are given with the
//     construction timed (".../with_build") and untimed (".../prebuilt").
//     itchcpp grows as it goes; its construction cannot be separated and is
//     always timed.
//
// For an A/B valid under the repository's rules, run with
// --benchmark_repetitions=N --benchmark_enable_random_interleaving=true.

#include <lobwire/itch/book.hpp>
#include <lobwire/itch/itch.hpp>

#include <itch/book/book_manager.hpp>
#include <itch/parser.hpp>

#include "support/itch_fixtures.hpp"

#include <benchmark/benchmark.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace {

namespace li = lobwire::itch;
namespace fx = lobwire::itch::fixtures;

struct Corpus {
  std::string name;
  std::vector<std::byte> bytes;
  std::uint64_t messages = 0;
  li::BookCapacity cap{};
  using Order = std::variant<li::AddOrder, li::AddOrderMpid, li::OrderExecuted, li::OrderExecutedWithPrice,
                             li::OrderCancel, li::OrderDelete, li::OrderReplace>;
  std::vector<Order> mine;               // decoded order messages, lobwire structs
  std::vector<::itch::Message> theirs;   // the same messages, itchcpp variant
};

template <class T>
constexpr bool kIsOrder =
    std::is_same_v<T, li::AddOrder> || std::is_same_v<T, li::AddOrderMpid> || std::is_same_v<T, li::OrderExecuted> ||
    std::is_same_v<T, li::OrderExecutedWithPrice> || std::is_same_v<T, li::OrderCancel> ||
    std::is_same_v<T, li::OrderDelete> || std::is_same_v<T, li::OrderReplace>;

bool is_order(const ::itch::Message& m) {
  return std::holds_alternative<::itch::AddOrderMessage>(m) ||
         std::holds_alternative<::itch::AddOrderMPIDAttributionMessage>(m) ||
         std::holds_alternative<::itch::OrderExecutedMessage>(m) ||
         std::holds_alternative<::itch::OrderExecutedWithPriceMessage>(m) ||
         std::holds_alternative<::itch::OrderCancelMessage>(m) || std::holds_alternative<::itch::OrderDeleteMessage>(m) ||
         std::holds_alternative<::itch::OrderReplaceMessage>(m);
}

[[noreturn]] void die(const char* what) {
  std::fprintf(stderr, "itch_book_bench: %s\n", what);
  std::exit(2);
}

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
    if (!in) die("cannot open LOBWIRE_ITCH_FILE");
    c.bytes.resize(cap);
    in.read(reinterpret_cast<char*>(c.bytes.data()), static_cast<std::streamsize>(cap));
    c.bytes.resize(static_cast<std::size_t>(in.gcount()));
    c.name = path;
  }
  const li::ReplayResult r = li::replay(c.bytes, [](const auto&) noexcept {});
  if (!r.ok() && r.error != li::Error::kTruncated) die("corpus rejected by the decoder");
  if (r.unknown != 0) die("corpus has unknown-type messages");
  // Trim a cut tail, and the end marker (itchcpp reads it as padding).
  c.bytes.resize(r.end_of_session ? r.offset - 2 : r.offset);
  c.messages = r.messages;

  // Pre-check: peak live counts (lobwire's capacity), no book errors, and
  // the final books agree with itchcpp's level by level.
  // 4M orders and 2M levels (and the default 8M level-array slots): about 450 MB, far above any synthetic corpus and
  // the early-day sample prefix. A pool-full error aborts below.
  auto big = std::make_unique<li::Book>(li::BookCapacity{1u << 22, 1u << 21});
  std::uint32_t peak_orders = 0;
  std::uint32_t peak_levels = 0;
  std::uint64_t errors = 0;
  std::set<std::uint16_t> locates;
  li::replay(c.bytes, [&](const auto& m) {
    errors += big->apply(m) == li::BookError::kOk ? 0u : 1u;
    if constexpr (kIsOrder<std::remove_cvref_t<decltype(m)>>) {
      c.mine.emplace_back(m);
      locates.insert(m.c.stock_locate);
    }
    peak_orders = std::max(peak_orders, big->live_orders());
    peak_levels = std::max(peak_levels, big->live_levels());
  });
  if (errors != 0) die("lobwire's book rejected messages in this corpus (or the pre-check pool is too small)");
  const std::uint32_t slots = big->used_level_slots();
  c.cap = li::BookCapacity{peak_orders + peak_orders / 8 + 16, peak_levels + peak_levels / 8 + 16,
                           slots + slots / 8 + 64};
  std::fprintf(stderr, "peak live orders %u, levels %u, level-array slots %u\n", peak_orders, peak_levels, slots);

  ::itch::Parser parser;
  ::itch::book::BookManager ref;
  parser.parse(std::span<const std::byte>(c.bytes), [&](const ::itch::Message& m) {
    ref.process(m);
    if (is_order(m)) c.theirs.push_back(m);
  });
  if (c.theirs.size() != c.mine.size()) die("decoders disagree on the number of order messages");
  for (std::uint16_t loc : locates) {
    const ::itch::book::L3Book* b = ref.book(loc);
    for (li::Side s : {li::Side::kBid, li::Side::kAsk}) {
      std::vector<li::LevelView> mine;
      big->for_each_order(loc, s, [&](const li::LevelView& l, const li::OrderView&) {
        if (mine.empty() || mine.back().price != l.price) mine.push_back(l);
      });
      std::vector<li::LevelView> theirs;
      if (b != nullptr) {
        for (const auto& l : b->depth(s == li::Side::kBid ? ::itch::book::Side::buy : ::itch::book::Side::sell)) {
          theirs.push_back(li::LevelView{static_cast<li::Price4>(l.price.raw()), l.shares, l.order_count});
        }
      }
      if (mine != theirs) die("final books differ from itchcpp's");
    }
  }
  return c;
}

const Corpus& corpus() {
  static const Corpus c = load_corpus();
  return c;
}

void finish(benchmark::State& state, std::uint64_t messages, std::size_t bytes) {
  state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations() * messages));
  if (bytes != 0) state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations() * bytes));
}

// --- File to book ------------------------------------------------------------

template <bool kTimeBuild>
void BM_LobwireFile(benchmark::State& state) {
  const Corpus& c = corpus();
  for (auto _ : state) {
    if constexpr (!kTimeBuild) state.PauseTiming();
    auto book = std::make_unique<li::Book>(c.cap);
    if constexpr (!kTimeBuild) state.ResumeTiming();
    std::uint64_t errors = 0;
    li::replay(c.bytes, [&](const auto& m) { errors += book->apply(m) == li::BookError::kOk ? 0u : 1u; });
    benchmark::DoNotOptimize(errors);
    if constexpr (!kTimeBuild) state.PauseTiming();
    book.reset();  // freeing is not timed in the prebuilt row either
    if constexpr (!kTimeBuild) state.ResumeTiming();
  }
  finish(state, c.messages, c.bytes.size());
}

void BM_ItchcppFile(benchmark::State& state) {
  const Corpus& c = corpus();
  ::itch::Parser parser;
  for (auto _ : state) {
    auto books = std::make_unique<::itch::book::BookManager>();
    parser.parse(std::span<const std::byte>(c.bytes), [&](const ::itch::Message& m) { books->process(m); });
    benchmark::DoNotOptimize(books->book_count());
    state.PauseTiming();
    books.reset();
    state.ResumeTiming();
  }
  finish(state, c.messages, c.bytes.size());
}

// --- Decoded order messages to book ------------------------------------------

template <bool kTimeBuild>
void BM_LobwireDecoded(benchmark::State& state) {
  const Corpus& c = corpus();
  for (auto _ : state) {
    if constexpr (!kTimeBuild) state.PauseTiming();
    auto book = std::make_unique<li::Book>(c.cap);
    if constexpr (!kTimeBuild) state.ResumeTiming();
    std::uint64_t errors = 0;
    for (const Corpus::Order& m : c.mine) {
      errors += std::visit([&](const auto& x) { return book->apply(x) == li::BookError::kOk ? 0u : 1u; }, m);
    }
    benchmark::DoNotOptimize(errors);
    if constexpr (!kTimeBuild) state.PauseTiming();
    book.reset();
    if constexpr (!kTimeBuild) state.ResumeTiming();
  }
  finish(state, c.mine.size(), 0);
}

void BM_ItchcppDecoded(benchmark::State& state) {
  const Corpus& c = corpus();
  for (auto _ : state) {
    auto books = std::make_unique<::itch::book::BookManager>();
    for (const ::itch::Message& m : c.theirs) books->process(m);
    benchmark::DoNotOptimize(books->book_count());
    state.PauseTiming();
    books.reset();
    state.ResumeTiming();
  }
  finish(state, c.theirs.size(), 0);
}

// lobwire's construction alone, for the capacity this corpus needs.
void BM_LobwireBuild(benchmark::State& state) {
  const Corpus& c = corpus();
  for (auto _ : state) {
    auto book = std::make_unique<li::Book>(c.cap);
    benchmark::DoNotOptimize(book.get());
    state.PauseTiming();
    book.reset();
    state.ResumeTiming();
  }
}

}  // namespace

int main(int argc, char** argv) {
  const Corpus& c = corpus();
  std::printf("corpus: %s, %llu messages, %zu order messages; books agree with itchcpp\n", c.name.c_str(),
              static_cast<unsigned long long>(c.messages), c.mine.size());
  std::printf("baseline: bbalouki/itchcpp v1.6.4 (23f8828), BookManager\n");
  benchmark::RegisterBenchmark("BM_LobwireFile/with_build", BM_LobwireFile<true>);
  benchmark::RegisterBenchmark("BM_LobwireFile/prebuilt", BM_LobwireFile<false>);
  benchmark::RegisterBenchmark("BM_ItchcppFile", BM_ItchcppFile);
  benchmark::RegisterBenchmark("BM_LobwireDecoded/with_build", BM_LobwireDecoded<true>);
  benchmark::RegisterBenchmark("BM_LobwireDecoded/prebuilt", BM_LobwireDecoded<false>);
  benchmark::RegisterBenchmark("BM_ItchcppDecoded", BM_ItchcppDecoded);
  benchmark::RegisterBenchmark("BM_LobwireBuild", BM_LobwireBuild);
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();
  return 0;
}
