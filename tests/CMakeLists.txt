include(GoogleTest)

add_executable(lobwire_tests version_test.cpp)
target_link_libraries(lobwire_tests PRIVATE lobwire::lobwire lobwire_options GTest::gtest_main)
gtest_discover_tests(lobwire_tests)
