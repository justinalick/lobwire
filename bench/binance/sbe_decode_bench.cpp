// Throughput: lobwire's hand-written Binance SBE decoder versus the sbe-tool
// generated reference (reference/binance_sbetool.cpp), on the same frames in
// the same memory.
//
// Corpus: the committed synthetic fixtures (fixtures/binance/frames.hex). v0.3
// uses synthetic data only, so the per-template numbers are the ones to
// compare; the "all" mix is an assumed message mix, not the live feed's.
//
// Frames are copied back to back into one buffer, each at an arbitrary
// (unaligned) offset as a websocket payload would be. Before any timing every
// frame is decoded by both and the outputs compared; the run aborts on any
// rejection or difference.
//
// One iteration decodes every frame of the selected template once.
// bytes_per_second counts frame bytes; items_per_second counts messages.
//
// Three decoders: lobwire, sbe-tool as shipped (bounds checks on), and the
// same sbe-tool wrapper compiled with SBE_NO_BOUNDS_CHECK (BM_SbeToolUnchecked).
// The headline comparison is lobwire versus checked sbe-tool, both safe on
// untrusted input. The unchecked row is an unsafe speed ceiling, not a
// competitor: it reads out of bounds on a malformed frame. Every frame is
// first accepted by both checked decoders, and the unchecked one must agree.
//
// For an A/B that is valid under the repository's rules, run with
// --benchmark_repetitions=N --benchmark_enable_random_interleaving=true so
// the baseline is rerun interleaved in the same session.

#include "binance_sbetool.hpp"
#include "support/binance_fixtures.hpp"

#include <lobwire/binance/sbe.hpp>

#include <benchmark/benchmark.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <vector>

namespace {

using namespace lobwire::binance;

struct Corpus {
  std::vector<std::byte> arena;
  std::vector<std::span<const std::byte>> frames;
};

const Corpus& TheCorpus() {
  static const Corpus c = [] {
    const auto frames = fixtures::load_frames(LOBWIRE_FIXTURE_DIR "/binance/frames.hex");
    Corpus out;
    std::size_t total = 0;
    for (const auto& f : frames) total += f.size();
    out.arena.resize(total);
    std::size_t at = 0;
    for (const auto& f : frames) {
      std::memcpy(out.arena.data() + at, f.data(), f.size());
      at += f.size();
    }
    at = 0;
    for (const auto& f : frames) {
      out.frames.emplace_back(out.arena.data() + at, f.size());
      at += f.size();
    }
    return out;
  }();
  return c;
}

struct Selected {
  std::vector<std::size_t> idx;
  std::size_t bytes = 0;
};

// 0 all, 1 trade, 2 bestBidAsk, 3 depth20, 4 depth.
std::size_t Slot(TemplateId t) {
  return 1 + (static_cast<std::size_t>(t) - static_cast<std::size_t>(TemplateId::kTrades));
}

const std::vector<Selected>& BySelection() {
  static const std::vector<Selected> sel = [] {
    const Corpus& c = TheCorpus();
    std::vector<Selected> out(5);
    fixtures::Output a;
    fixtures::Output b;
    for (std::size_t i = 0; i < c.frames.size(); ++i) {
      const DecodeResult r = decode(c.frames[i], a.msg);
      const DecodeError e = reference::decode_sbetool(c.frames[i], b.msg);
      if (!r.ok() || e != DecodeError::kOk || !same_message(a.msg, b.msg)) {
        std::fprintf(stderr, "corpus frame %zu: lobwire %s, sbe-tool %s\n", i, to_string(r.error), to_string(e));
        std::exit(2);
      }
      // Only after both checked decoders accepted the frame.
      const DecodeError u = reference::decode_sbetool_unchecked(c.frames[i], b.msg);
      if (u != DecodeError::kOk || !same_message(a.msg, b.msg)) {
        std::fprintf(stderr, "corpus frame %zu: unchecked sbe-tool %s or differs\n", i, to_string(u));
        std::exit(2);
      }
      for (std::size_t s : {std::size_t{0}, Slot(a.msg.type)}) {
        out[s].idx.push_back(i);
        out[s].bytes += c.frames[i].size();
      }
    }
    std::fprintf(stderr, "corpus: %zu frames checked equal\n", out[0].idx.size());
    return out;
  }();
  return sel;
}

template <typename Decode>
void Run(benchmark::State& state, Decode&& dec) {
  const Corpus& c = TheCorpus();
  const Selected& s = BySelection()[static_cast<std::size_t>(state.range(0))];
  fixtures::Output o;
  for (auto _ : state) {
    for (std::size_t i : s.idx) {
      auto r = dec(c.frames[i], o.msg);
      benchmark::DoNotOptimize(r);
      benchmark::DoNotOptimize(o.msg);
    }
  }
  state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations() * s.idx.size()));
  state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations() * s.bytes));
}

void BM_Lobwire(benchmark::State& state) {
  Run(state, [](std::span<const std::byte> f, Message& m) { return decode(f, m); });
}

void BM_SbeTool(benchmark::State& state) {
  Run(state, [](std::span<const std::byte> f, Message& m) { return reference::decode_sbetool(f, m); });
}

// Unsafe ceiling; see the file comment.
void BM_SbeToolUnchecked(benchmark::State& state) {
  Run(state, [](std::span<const std::byte> f, Message& m) {
    return reference::decode_sbetool_unchecked(f, m);
  });
}

void Templates(benchmark::Benchmark* b) {
  b->ArgName("template");  // 0 all, 1 trade, 2 bestBidAsk, 3 depth20, 4 depth
  for (int i = 0; i < 5; ++i) b->Arg(i);
}

BENCHMARK(BM_Lobwire)->Apply(Templates);
BENCHMARK(BM_SbeTool)->Apply(Templates);
BENCHMARK(BM_SbeToolUnchecked)->Apply(Templates);

}  // namespace

int main(int argc, char** argv) {
  benchmark::AddCustomContext("corpus", "fixtures/binance (synthetic)");
  benchmark::AddCustomContext("sbe_tool_version", "1.42.1");
  benchmark::AddCustomContext("sbe_tool_unchecked", "BM_SbeToolUnchecked: SBE_NO_BOUNDS_CHECK, unsafe ceiling");
  benchmark::AddCustomContext("template_arg", "0 all, 1 trade, 2 bestBidAsk, 3 depth20, 4 depth");
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
  BySelection();  // validate before timing
  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();
  return 0;
}
