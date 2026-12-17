# lobwire

lobwire is a C++20 market data path from wire to book, built one stage at a time. Each stage is
tested under sanitizers and benchmarked against named baselines on documented hardware, and
losing results are published alongside winning ones. See [ROADMAP.md](ROADMAP.md) for scope,
release plan, and acceptance criteria.

## What exists today

| Stage | Status | Results |
| --- | --- | --- |
| v0.1 lock-free SPSC ring, latency harness | Released (v0.1.0, v0.1.1) | [docs/v0.1-results.md](docs/v0.1-results.md) |
| v0.2 Hyperliquid websocket JSON parser | Released (v0.2.0) | [docs/v0.2-results.md](docs/v0.2-results.md) |
| v0.3 Binance spot SBE market data decoder | Released (v0.3.0) | [docs/v0.3-results.md](docs/v0.3-results.md) |
| Rerun of v0.1.1 to v0.3 after review | Measured 2026-12-14 | [docs/audit-rerun-results.md](docs/audit-rerun-results.md) |
| v0.4 Nasdaq ITCH 5.0 replay parser | Measured 2026-12-15, not released | [docs/v0.4-results.md](docs/v0.4-results.md) |
| v0.5 ITCH order book, UDP replay, end-to-end pipeline | Measured 2026-12-17, not released | [docs/v0.5-results.md](docs/v0.5-results.md) |

The pipeline replays files over UDP loopback (synthetic data, or a Nasdaq sample file you download
yourself); nothing here connects to a live feed.

## Build and test

Requires:

- CMake 3.24 or newer (the rigtorp SPSCQueue baseline needs it) and Ninja or Make.
- GCC or Clang with C++20 support.
- Boost headers 1.74 or newer for the Boost.Lockfree baseline (`libboost-dev` on Debian and
  Ubuntu, `brew install boost` on macOS).
- zlib headers for HdrHistogram logs (`zlib1g-dev`).
- A Java runtime, 17 or newer (`openjdk-17-jre-headless`), whenever tests, benchmarks, or fuzzers
  are enabled. Configure runs Real Logic's sbe-tool to generate the v0.3 reference decoder and
  fails without Java.
- Network access on the first configure. GoogleTest, Google Benchmark, rigtorp SPSCQueue,
  HdrHistogram_c, and simdjson are fetched at pinned versions; the Binance SBE schema and the
  sbe-tool jar are downloaded and checked against pinned SHA-256 hashes. Set
  `LOBWIRE_DOWNLOAD_CACHE` to a directory to keep the downloads across build trees.

To build only the library, with no Java and no third-party downloads:

```sh
cmake -S . -B build -G Ninja -DLOBWIRE_BUILD_TESTS=OFF -DLOBWIRE_BUILD_BENCH=OFF
```

Full build with tests and benchmarks:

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
`-march=native`, off by default), `LOBWIRE_BUILD_TESTS`, `LOBWIRE_BUILD_BENCH`, `LOBWIRE_FUZZ`
(libFuzzer targets, Clang only).

## License

MIT. See [LICENSE](LICENSE).
