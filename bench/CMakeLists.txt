add_executable(lobwire_bench version_bench.cpp)
target_link_libraries(lobwire_bench PRIVATE lobwire::lobwire lobwire_options benchmark::benchmark_main)

# Baselines: rigtorp SPSCQueue (FetchContent, pinned tag) and Boost.Lockfree
# (system Boost, headers only; the version is recorded in every result).
add_library(lobwire_baselines INTERFACE)
target_link_libraries(lobwire_baselines INTERFACE lobwire::lobwire SPSCQueue::SPSCQueue Boost::headers)

find_package(Threads REQUIRED)
add_executable(lobwire_throughput_bench throughput_bench.cpp)
target_link_libraries(lobwire_throughput_bench PRIVATE
  lobwire_baselines lobwire_options benchmark::benchmark Threads::Threads)

if(LOBWIRE_BUILD_TESTS)
  include(GoogleTest)
  add_executable(lobwire_queues_test queues_test.cpp)
  target_link_libraries(lobwire_queues_test PRIVATE lobwire_baselines lobwire_options GTest::gtest_main)
  gtest_discover_tests(lobwire_queues_test)
endif()

# Latency harness (issues #17 to #19).
add_executable(lobwire_latency latency/latency_harness.cpp)
target_link_libraries(lobwire_latency PRIVATE
  lobwire_baselines lobwire_options hdr_histogram_static Threads::Threads)
# Recorded in every result's machine block.
string(TOUPPER "${CMAKE_BUILD_TYPE}" _lw_bt)
target_compile_definitions(lobwire_latency PRIVATE
  "LOBWIRE_CXX_FLAGS=\"${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_lw_bt}} (${CMAKE_BUILD_TYPE})\"")

if(LOBWIRE_BUILD_TESTS)
  # Smoke runs: the harness starts, measures, and writes its outputs. --dev
  # because CI runners are not qualified machines; the numbers are discarded.
  add_test(NAME latency_smoke_closed
           COMMAND lobwire_latency --dev --samples 2000 --warmup-samples 1000
                   --warmup-seconds 0 --no-mlock --queue lobwire64)
  add_test(NAME latency_smoke_open
           COMMAND lobwire_latency --dev --mode open --rate 200000 --samples 2000
                   --warmup-samples 1000 --warmup-seconds 0 --no-mlock --queue rigtorp --capacity 64)
endif()

add_executable(lobwire_hiccup hiccup.cpp)
target_link_libraries(lobwire_hiccup PRIVATE lobwire_options Threads::Threads)

# v0.2: Hyperliquid parser versus simdjson On Demand.
add_executable(lobwire_hl_bench hl/hl_parse_bench.cpp)
target_link_libraries(lobwire_hl_bench PRIVATE lobwire_hl_simdjson lobwire_options benchmark::benchmark)
target_compile_definitions(lobwire_hl_bench PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
if(LOBWIRE_BUILD_TESTS)
  # Smoke run: corpus validation plus one short pass of each benchmark.
  add_test(NAME hl_bench_smoke COMMAND lobwire_hl_bench --benchmark_min_time=0.01s)
endif()

# v0.2: per-message parse latency, lobwire versus simdjson.
add_executable(lobwire_hl_latency hl/hl_latency.cpp)
target_link_libraries(lobwire_hl_latency PRIVATE lobwire_hl_simdjson lobwire_options hdr_histogram_static)
target_compile_definitions(lobwire_hl_latency PRIVATE
  LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures"
  "LOBWIRE_CXX_FLAGS=\"${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_lw_bt}} (${CMAKE_BUILD_TYPE})\"")
if(LOBWIRE_BUILD_TESTS)
  add_test(NAME hl_latency_smoke COMMAND lobwire_hl_latency --dev --passes 2)
endif()

# v0.3: Binance SBE decoder versus sbe-tool generated C++.
add_executable(lobwire_binance_bench binance/sbe_decode_bench.cpp)
target_include_directories(lobwire_binance_bench PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(lobwire_binance_bench PRIVATE lobwire_binance_sbetool lobwire_binance_sbetool_unchecked
                      lobwire_options benchmark::benchmark)
target_compile_definitions(lobwire_binance_bench PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
if(LOBWIRE_BUILD_TESTS)
  add_test(NAME binance_bench_smoke COMMAND lobwire_binance_bench --benchmark_min_time=0.01s)
endif()

# v0.3: per-message decode latency, lobwire versus sbe-tool.
add_executable(lobwire_binance_latency binance/sbe_latency.cpp)
target_include_directories(lobwire_binance_latency PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(lobwire_binance_latency PRIVATE lobwire_binance_sbetool lobwire_options hdr_histogram_static)
target_compile_definitions(lobwire_binance_latency PRIVATE
  LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures"
  "LOBWIRE_CXX_FLAGS=\"${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_lw_bt}} (${CMAKE_BUILD_TYPE})\"")
if(LOBWIRE_BUILD_TESTS)
  add_test(NAME binance_latency_smoke COMMAND lobwire_binance_latency --dev --passes 2)
endif()

# v0.4: ITCH 5.0 replay versus bbalouki/itchcpp (eager parser and overlay).
add_executable(lobwire_itch_bench itch/itch_bench.cpp)
target_include_directories(lobwire_itch_bench PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(lobwire_itch_bench PRIVATE lobwire::itch itchcpp_upstream lobwire_options benchmark::benchmark)
target_compile_definitions(lobwire_itch_bench PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
if(LOBWIRE_BUILD_TESTS)
  add_test(NAME itch_bench_smoke COMMAND lobwire_itch_bench --benchmark_min_time=0.01s)
endif()

# v0.5: ITCH book throughput, lobwire versus itchcpp's BookManager.
add_executable(lobwire_itch_book_bench itch/itch_book_bench.cpp)
target_include_directories(lobwire_itch_book_bench PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(lobwire_itch_book_bench PRIVATE lobwire::itch itchcpp_upstream lobwire_options
                      benchmark::benchmark)
target_compile_definitions(lobwire_itch_book_bench PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
if(LOBWIRE_BUILD_TESTS)
  add_test(NAME itch_book_bench_smoke COMMAND lobwire_itch_book_bench --benchmark_min_time=0.01s)
endif()

# v0.4: per-message parse latency, lobwire versus itchcpp.
add_executable(lobwire_itch_latency itch/itch_latency.cpp)
target_include_directories(lobwire_itch_latency PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(lobwire_itch_latency PRIVATE lobwire::itch itchcpp_upstream lobwire_options hdr_histogram_static)
target_compile_definitions(lobwire_itch_latency PRIVATE
  LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures"
  "LOBWIRE_CXX_FLAGS=\"${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_lw_bt}} (${CMAKE_BUILD_TYPE})\"")
if(LOBWIRE_BUILD_TESTS)
  add_test(NAME itch_latency_smoke COMMAND lobwire_itch_latency --dev --passes 2)
endif()

# v0.4: field-by-field lobwire vs itchcpp check on a user-downloaded file.
add_executable(lobwire_itch_check itch/itch_check.cpp)
target_link_libraries(lobwire_itch_check PRIVATE lobwire_itch_itchcpp lobwire_options)

# v0.5: final-book lobwire vs itchcpp check on a user-downloaded file.
add_executable(lobwire_itch_book_check itch/itch_book_check.cpp)
target_link_libraries(lobwire_itch_book_check PRIVATE lobwire_itch_book_itchcpp lobwire_options)

# v0.5: UDP replay sender and receiver check (lobwire datagrams, Linux).
add_executable(lobwire_itch_udp_send feed/itch_udp_send.cpp)
target_include_directories(lobwire_itch_udp_send PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(lobwire_itch_udp_send PRIVATE lobwire::feed lobwire::itch lobwire_options)
target_compile_definitions(lobwire_itch_udp_send PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
add_executable(lobwire_itch_udp_recv feed/itch_udp_recv.cpp)
target_link_libraries(lobwire_itch_udp_recv PRIVATE lobwire::feed lobwire::itch lobwire_options)
if(LOBWIRE_BUILD_TESTS)
  add_test(NAME itch_udp_loopback_smoke
           COMMAND ${PROJECT_SOURCE_DIR}/scripts/feed-loopback-smoke.sh
                   $<TARGET_FILE:lobwire_itch_udp_send> $<TARGET_FILE:lobwire_itch_udp_recv>)
endif()

# v0.5: wire-to-book pipeline harness (fused and split), per-stage latency.
add_executable(lobwire_itch_pipeline feed/itch_pipeline.cpp)
target_link_libraries(lobwire_itch_pipeline PRIVATE lobwire::feed lobwire::itch lobwire_options hdr_histogram_static
                      Threads::Threads)
target_compile_definitions(lobwire_itch_pipeline PRIVATE
  "LOBWIRE_CXX_FLAGS=\"${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_lw_bt}} (${CMAKE_BUILD_TYPE})\"")
if(LOBWIRE_BUILD_TESTS)
  add_test(NAME itch_pipeline_smoke
           COMMAND ${PROJECT_SOURCE_DIR}/scripts/pipeline-smoke.sh
                   $<TARGET_FILE:lobwire_itch_udp_send> $<TARGET_FILE:lobwire_itch_pipeline>)
endif()
