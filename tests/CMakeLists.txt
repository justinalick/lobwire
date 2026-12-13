include(GoogleTest)

add_executable(lobwire_tests version_test.cpp spsc_ring_test.cpp)
target_link_libraries(lobwire_tests PRIVATE lobwire::lobwire lobwire_options GTest::gtest_main)
gtest_discover_tests(lobwire_tests)

# Separate executable: it replaces global operator new, which is program-wide.
# Not built under sanitizers: ASan and TSan ship their own operator new and
# delete, which collide with ours (duplicate symbols under Clang TSan,
# alloc-dealloc-mismatch reports under GCC ASan). The Release jobs for both
# compilers run it.
if(NOT LOBWIRE_SANITIZERS)
  add_executable(lobwire_alloc_tests spsc_ring_alloc_test.cpp)
  target_link_libraries(lobwire_alloc_tests PRIVATE lobwire::lobwire lobwire_options GTest::gtest_main)
  gtest_discover_tests(lobwire_alloc_tests)
endif()
