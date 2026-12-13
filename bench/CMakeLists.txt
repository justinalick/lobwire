add_executable(lobwire_bench version_bench.cpp)
target_link_libraries(lobwire_bench PRIVATE lobwire::lobwire lobwire_options benchmark::benchmark_main)
