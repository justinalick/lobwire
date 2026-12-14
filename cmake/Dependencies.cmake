# Third-party dependencies, pinned to exact release tags.
# Tag existence and commit verified with `git ls-remote` on 2026-12-13:
#   googletest v1.18.0 -> 063de7e9578f82b369302001269680b4b1553359
#   benchmark  v1.10.0 -> a6b4a9f00b36c19af9997d68a1cf6e0b5b3d032c (annotated tag object f2bc56f3)
include(FetchContent)

if(LOBWIRE_BUILD_TESTS)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.18.0
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(googletest)
endif()

if(LOBWIRE_BUILD_BENCH)
  set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_WERROR OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
    benchmark
    GIT_REPOSITORY https://github.com/google/benchmark.git
    GIT_TAG v1.10.0
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(benchmark)
endif()

if(LOBWIRE_BUILD_BENCH)
  # Baseline 1: rigtorp SPSCQueue, header only.
  # v2.0.1 -> cd49c7cb430fbb298d981c1793c0d46348c4c9d5 (annotated tag object a3136134),
  # verified with `git ls-remote` on 2026-12-13.
  FetchContent_Declare(
    spscqueue
    GIT_REPOSITORY https://github.com/rigtorp/SPSCQueue.git
    GIT_TAG v2.0.1
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(spscqueue)

  # Baseline 2: Boost.Lockfree spsc_queue from the system Boost (headers only).
  # Not fetched: Boost.Lockfree pulls in a large part of Boost. CI installs
  # the runner image's libboost-dev, so the version can change with the image;
  # the exact version used is printed in every benchmark result via
  # BOOST_LIB_VERSION.
  find_package(Boost 1.74 REQUIRED CONFIG)
endif()

if(LOBWIRE_BUILD_BENCH)
  # HdrHistogram_c for the latency harness, with interval-log support (needs
  # zlib). 0.12.1 is a lightweight tag on 30e9ce6ef5dcdc60f9270e1ca03c0966eaaf71d0,
  # verified with `git ls-remote` on 2026-12-13.
  set(HDR_HISTOGRAM_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
  set(HDR_HISTOGRAM_BUILD_SHARED OFF CACHE BOOL "" FORCE)
  set(HDR_HISTOGRAM_INSTALL_SHARED OFF CACHE BOOL "" FORCE)
  set(HDR_HISTOGRAM_INSTALL_STATIC OFF CACHE BOOL "" FORCE)
  set(HDR_LOG_REQUIRED ON CACHE BOOL "" FORCE)
  FetchContent_Declare(
    hdrhistogram
    GIT_REPOSITORY https://github.com/HdrHistogram/HdrHistogram_c.git
    GIT_TAG 0.12.1
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(hdrhistogram)
endif()

if(LOBWIRE_BUILD_TESTS OR LOBWIRE_BUILD_BENCH OR LOBWIRE_FUZZ)
  # simdjson On Demand: v0.2 baseline and differential-test reference for the
  # Hyperliquid parser. v5.4.1 -> e1aec421bdbb6c0c177ba2c7c8ebb353faa11f5b
  # (annotated tag object ae6ce6ef), verified with `git ls-remote` on 2026-12-13.
  set(SIMDJSON_DEVELOPER_MODE OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
    simdjson
    GIT_REPOSITORY https://github.com/simdjson/simdjson.git
    GIT_TAG v5.4.1
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(simdjson)
endif()

if(LOBWIRE_BUILD_TESTS OR LOBWIRE_BUILD_BENCH OR LOBWIRE_FUZZ)
  include(${CMAKE_CURRENT_LIST_DIR}/BinanceSbeTool.cmake)
endif()

if(LOBWIRE_BUILD_TESTS OR LOBWIRE_BUILD_BENCH OR LOBWIRE_FUZZ)
  # bbalouki/itchcpp: v0.4 baseline and differential-test reference for the
  # ITCH 5.0 parser (MIT). v1.6.4 -> 23f882809f7b323454359afc5e50215db7d014f7
  # (annotated tag object 61e1a24c), verified with `git ls-remote` on
  # 2026-12-14. Pinned by commit. Its own CMakeLists uses CMAKE_SOURCE_DIR
  # and cannot be added as a subproject, so it is only downloaded here
  # (SOURCE_SUBDIR names a directory with no CMakeLists.txt) and the two
  # translation units the parser needs are compiled in reference/.
  FetchContent_Declare(
    itchcpp
    GIT_REPOSITORY https://github.com/bbalouki/itchcpp.git
    GIT_TAG 23f882809f7b323454359afc5e50215db7d014f7
    GIT_SUBMODULES ""
    SOURCE_SUBDIR lobwire-do-not-configure
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(itchcpp)
endif()
