include(GoogleTest)

add_executable(lobwire_tests version_test.cpp spsc_ring_test.cpp hl_decimal_test.cpp hl_decimal_property_test.cpp hl_hex_test.cpp hl_parser_test.cpp)
target_link_libraries(lobwire_tests PRIVATE lobwire::lobwire lobwire::hl lobwire_options GTest::gtest_main)
target_compile_definitions(lobwire_tests PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures"
                                            LOBWIRE_PROJECT_VERSION="${PROJECT_VERSION}")
gtest_discover_tests(lobwire_tests)

add_executable(lobwire_hl_differential_tests hl_differential_test.cpp)
target_link_libraries(lobwire_hl_differential_tests PRIVATE lobwire_hl_simdjson lobwire_options GTest::gtest_main)
target_compile_definitions(lobwire_hl_differential_tests PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
gtest_discover_tests(lobwire_hl_differential_tests)

add_executable(lobwire_binance_tests binance_sbe_test.cpp)
target_link_libraries(lobwire_binance_tests PRIVATE lobwire::binance lobwire_options GTest::gtest_main)
target_compile_definitions(lobwire_binance_tests PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
gtest_discover_tests(lobwire_binance_tests)

add_executable(lobwire_binance_differential_tests binance_differential_test.cpp)
target_link_libraries(lobwire_binance_differential_tests PRIVATE lobwire_binance_sbetool lobwire_options GTest::gtest_main)
target_compile_definitions(lobwire_binance_differential_tests PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
gtest_discover_tests(lobwire_binance_differential_tests)

add_executable(lobwire_itch_tests itch_test.cpp)
target_link_libraries(lobwire_itch_tests PRIVATE lobwire::itch lobwire_options GTest::gtest_main)
target_compile_definitions(lobwire_itch_tests PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
gtest_discover_tests(lobwire_itch_tests)

add_executable(lobwire_itch_book_tests itch_book_test.cpp)
target_link_libraries(lobwire_itch_book_tests PRIVATE lobwire::itch lobwire_options GTest::gtest_main)
target_compile_definitions(lobwire_itch_book_tests PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
gtest_discover_tests(lobwire_itch_book_tests)

add_executable(lobwire_itch_book_differential_tests itch_book_differential_test.cpp)
target_link_libraries(lobwire_itch_book_differential_tests PRIVATE lobwire_itch_book_itchcpp lobwire_options
                      GTest::gtest_main)
target_compile_definitions(lobwire_itch_book_differential_tests PRIVATE
                           LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
gtest_discover_tests(lobwire_itch_book_differential_tests)

add_executable(lobwire_feed_tests feed_test.cpp)
target_link_libraries(lobwire_feed_tests PRIVATE lobwire::feed lobwire::itch lobwire_options GTest::gtest_main)
target_compile_definitions(lobwire_feed_tests PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
gtest_discover_tests(lobwire_feed_tests)

add_executable(lobwire_itch_differential_tests itch_differential_test.cpp)
target_link_libraries(lobwire_itch_differential_tests PRIVATE lobwire_itch_itchcpp lobwire_options GTest::gtest_main)
target_compile_definitions(lobwire_itch_differential_tests PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
gtest_discover_tests(lobwire_itch_differential_tests)

# Separate executable: it replaces global operator new, which is program-wide.
# Not built under sanitizers: ASan and TSan ship their own operator new and
# delete, which collide with ours (duplicate symbols under Clang TSan,
# alloc-dealloc-mismatch reports under GCC ASan). The Release jobs for both
# compilers run it.
if(NOT LOBWIRE_SANITIZERS)
  add_executable(lobwire_alloc_tests spsc_ring_alloc_test.cpp)
  target_link_libraries(lobwire_alloc_tests PRIVATE lobwire::lobwire lobwire_options GTest::gtest_main)
  gtest_discover_tests(lobwire_alloc_tests)

  add_executable(lobwire_hl_alloc_tests hl_parser_alloc_test.cpp support/counting_new.cpp)
  target_link_libraries(lobwire_hl_alloc_tests PRIVATE lobwire::hl lobwire_options GTest::gtest_main)
  target_compile_definitions(lobwire_hl_alloc_tests PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
  gtest_discover_tests(lobwire_hl_alloc_tests)

  add_executable(lobwire_binance_alloc_tests binance_sbe_alloc_test.cpp support/counting_new.cpp)
  target_link_libraries(lobwire_binance_alloc_tests PRIVATE lobwire::binance lobwire_options GTest::gtest_main)
  target_compile_definitions(lobwire_binance_alloc_tests PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
  gtest_discover_tests(lobwire_binance_alloc_tests)

  add_executable(lobwire_itch_alloc_tests itch_alloc_test.cpp support/counting_new.cpp)
  target_link_libraries(lobwire_itch_alloc_tests PRIVATE lobwire::itch lobwire_options GTest::gtest_main)
  target_compile_definitions(lobwire_itch_alloc_tests PRIVATE LOBWIRE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/fixtures")
  gtest_discover_tests(lobwire_itch_alloc_tests)
endif()

# The ITCH fixture generator (scripts/gen-itch-fixtures.py): output unchanged,
# and generation time linear in --orders (the large benchmark corpus is 5M).
find_package(Python3 3.8 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME itch_fixture_generator
           COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/gen_itch_fixtures_test.py)
endif()
