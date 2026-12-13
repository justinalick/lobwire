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
