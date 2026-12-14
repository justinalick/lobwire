# lobwire

lobwire is a C++20 market data path from wire to book: a socket, feed-specific parsers for
Hyperliquid JSON, Binance spot SBE, and Nasdaq ITCH 5.0, a lock-free single-producer
single-consumer ring, and an order book. Each stage is tested under sanitizers and benchmarked
against named baselines on documented hardware, and losing results are published alongside
winning ones. See [ROADMAP.md](ROADMAP.md) for scope, release plan, and acceptance criteria.

**Status:** v0.1 (SPSC ring), v0.2 (Hyperliquid parser), and v0.3 (Binance SBE decoder) are
done. Results, losses included: [docs/v0.1-results.md](docs/v0.1-results.md),
[docs/v0.2-results.md](docs/v0.2-results.md), and [docs/v0.3-results.md](docs/v0.3-results.md).

## Build and test

Requires CMake 3.24 or newer (the rigtorp SPSCQueue baseline needs it), GCC or Clang with C++20
support, and Boost headers 1.74 or newer for the Boost.Lockfree baseline (`libboost-dev` on
Debian and Ubuntu, `brew install boost` on macOS), and zlib headers for HdrHistogram logs (`zlib1g-dev`). GoogleTest, Google Benchmark, rigtorp
SPSCQueue, and HdrHistogram_c are fetched at configure time at pinned release tags. Configure with
`-DLOBWIRE_BUILD_BENCH=OFF` to build without benchmarks and baselines.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Sanitizer builds (ThreadSanitizer cannot be combined with AddressSanitizer):

```sh
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DLOBWIRE_ASAN=ON -DLOBWIRE_UBSAN=ON
cmake -S . -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DLOBWIRE_TSAN=ON
```

Options: `LOBWIRE_ASAN`, `LOBWIRE_UBSAN`, `LOBWIRE_TSAN`, `LOBWIRE_NATIVE` (adds
`-march=native`, off by default), `LOBWIRE_BUILD_TESTS`, `LOBWIRE_BUILD_BENCH`.

## License

MIT. See [LICENSE](LICENSE).
