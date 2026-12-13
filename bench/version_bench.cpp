// Placeholder so the benchmark target builds. Measures nothing meaningful.
#include <lobwire/version.hpp>

#include <benchmark/benchmark.h>

static void BM_VersionSize(benchmark::State& state) {
  for (auto _ : state) {
    benchmark::DoNotOptimize(lobwire::version.size());
  }
}
BENCHMARK(BM_VersionSize);
