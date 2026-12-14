// Throughput: lobwire's specialized Hyperliquid parser versus the simdjson On
// Demand reference (reference/hl_simdjson.cpp), on the same frames in the
// same memory.
//
// Corpus: LOBWIRE_HL_CORPUS=<dir> (a recording from scripts/hl-record.py),
// else the committed synthetic fixtures. Published numbers must say which.
// Frames for channels the parsers do not handle (subscriptionResponse, pong)
// are dropped before timing. Before any timing, every frame is parsed by both
// and the outputs compared; the run aborts on any rejection or difference,
// because a benchmark of a parser that is wrong on its input is meaningless.
//
// One iteration parses every frame of the selected channel once.
// bytes_per_second counts frame bytes (not padding); items_per_second is
// messages.
//
// Order: BM_<Parser> walks the frames in file order, so with a small corpus the
// branch predictor can learn the whole repeating sequence and every frame sits
// in L1/L2. BM_<Parser>Shuffled walks the same frames in one fixed random
// permutation (seed 1, identical for both parsers). Neither is a cold-cache
// number on its own; for that, point the corpus variable at a generated corpus
// much larger than the last-level cache (see the bench-box scripts) and read
// the shuffled rows. Report these alongside the file-order rows, not instead.

#include "corpus.hpp"
#include "hl_simdjson.hpp"

#include <lobwire/hl/messages.hpp>

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace lobwire::hl;

struct Selected {
  const bench::Corpus* corpus = nullptr;
  std::vector<std::size_t> idx;
  std::vector<std::size_t> shuffled;  // idx in one fixed random order
  std::size_t bytes = 0;
};

const bench::Corpus& TheCorpus() {
  static const bench::Corpus c = bench::load_corpus(bench::corpus_dir());
  return c;
}

// Validates the corpus once and splits it by channel.
const std::vector<Selected>& BySelection() {
  static const std::vector<Selected> sel = [] {
    const bench::Corpus& c = TheCorpus();
    std::vector<Selected> out(4);  // all, l2Book, trades, bbo
    for (auto& s : out) s.corpus = &c;
    std::vector<Trade> ta(4096), tb(4096);
    Message a, b;
    a.trade_buf = ta;
    b.trade_buf = tb;
    reference::SimdjsonParser ref;
    std::size_t skipped = 0;
    for (std::size_t i = 0; i < c.size(); ++i) {
      const ParseResult r = parse_message(c.frame(i), c.coins, a);
      if (r.error == ParseError::kUnsupportedChannel) {
        ++skipped;
        continue;
      }
      const ParseError e = ref.parse(c.padded(i), c.coins, b);
      if (!r.ok() || e != ParseError::kOk || !bench::same_message(a, b)) {
        std::fprintf(stderr, "corpus frame %zu: lobwire %s at %u, simdjson %s, outputs %s\n", i,
                     to_string(r.error), r.offset, to_string(e), bench::same_message(a, b) ? "equal" : "differ");
        std::exit(2);
      }
      const auto ch = static_cast<std::size_t>(a.channel);
      for (std::size_t s : {std::size_t{0}, ch}) {
        out[s].idx.push_back(i);
        out[s].bytes += c.frame(i).size();
      }
    }
    for (auto& s : out) {
      s.shuffled = s.idx;
      std::mt19937_64 rng(1);
      std::shuffle(s.shuffled.begin(), s.shuffled.end(), rng);
    }
    std::fprintf(stderr, "corpus %s: %zu frames checked equal, %zu unsupported-channel frames skipped\n",
                 c.dir.c_str(), out[0].idx.size(), skipped);
    return out;
  }();
  return sel;
}

template <bool Shuffled>
void BM_Lobwire(benchmark::State& state) {
  const Selected& s = BySelection()[static_cast<std::size_t>(state.range(0))];
  const std::vector<std::size_t>& order = Shuffled ? s.shuffled : s.idx;
  if (s.idx.empty()) {
    state.SkipWithError("no frames for this channel in the corpus");
    return;
  }
  std::vector<Trade> buf(4096);
  Message m;
  m.trade_buf = buf;
  for (auto _ : state) {
    for (std::size_t i : order) {
      ParseResult r = parse_message(s.corpus->frame(i), s.corpus->coins, m);
      benchmark::DoNotOptimize(r);
      benchmark::DoNotOptimize(m);
    }
  }
  state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations() * s.idx.size()));
  state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations() * s.bytes));
}

template <bool Shuffled>
void BM_Simdjson(benchmark::State& state) {
  const Selected& s = BySelection()[static_cast<std::size_t>(state.range(0))];
  const std::vector<std::size_t>& order = Shuffled ? s.shuffled : s.idx;
  if (s.idx.empty()) {
    state.SkipWithError("no frames for this channel in the corpus");
    return;
  }
  std::vector<Trade> buf(4096);
  Message m;
  m.trade_buf = buf;
  reference::SimdjsonParser ref;
  for (auto _ : state) {
    for (std::size_t i : order) {
      ParseError e = ref.parse(s.corpus->padded(i), s.corpus->coins, m);
      benchmark::DoNotOptimize(e);
      benchmark::DoNotOptimize(m);
    }
  }
  state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations() * s.idx.size()));
  state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations() * s.bytes));
}

void Channels(benchmark::Benchmark* b) {
  b->ArgName("channel");  // 0 all, 1 l2Book, 2 trades, 3 bbo
  for (int i = 0; i < 4; ++i) b->Arg(i);
}

// Names kept stable for the file-order rows (scripts filter on them).
BENCHMARK(BM_Lobwire<false>)->Name("BM_Lobwire")->Apply(Channels);
BENCHMARK(BM_Simdjson<false>)->Name("BM_Simdjson")->Apply(Channels);
BENCHMARK(BM_Lobwire<true>)->Name("BM_LobwireShuffled")->Apply(Channels);
BENCHMARK(BM_Simdjson<true>)->Name("BM_SimdjsonShuffled")->Apply(Channels);

}  // namespace

int main(int argc, char** argv) {
  benchmark::AddCustomContext("corpus", lobwire::hl::bench::corpus_dir());
  benchmark::AddCustomContext("simdjson_version", SIMDJSON_VERSION);
  benchmark::AddCustomContext("simdjson_builtin_implementation",
                              std::string(simdjson::builtin_implementation()->name()));
  benchmark::AddCustomContext("channel_arg", "0 all, 1 l2Book, 2 trades, 3 bbo");
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
  BySelection();  // validate before timing
  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();
  return 0;
}
