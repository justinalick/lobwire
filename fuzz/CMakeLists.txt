# libFuzzer targets. Configure with Clang and, normally, ASan+UBSan:
#   cmake -S . -B build-fuzz -G Ninja -DCMAKE_CXX_COMPILER=clang++ \
#     -DCMAKE_BUILD_TYPE=RelWithDebInfo -DLOBWIRE_FUZZ=ON -DLOBWIRE_ASAN=ON -DLOBWIRE_UBSAN=ON
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  message(FATAL_ERROR "LOBWIRE_FUZZ needs Clang (libFuzzer)")
endif()

add_executable(hl_parse_fuzz hl_parse_fuzz.cpp)
target_link_libraries(hl_parse_fuzz PRIVATE lobwire_hl_simdjson lobwire_options)
target_compile_options(hl_parse_fuzz PRIVATE -fsanitize=fuzzer)
target_link_options(hl_parse_fuzz PRIVATE -fsanitize=fuzzer)

add_executable(binance_sbe_fuzz binance_sbe_fuzz.cpp)
target_link_libraries(binance_sbe_fuzz PRIVATE lobwire_binance_sbetool lobwire_options)
target_compile_options(binance_sbe_fuzz PRIVATE -fsanitize=fuzzer)
target_link_options(binance_sbe_fuzz PRIVATE -fsanitize=fuzzer)

add_executable(itch_fuzz itch_fuzz.cpp)
target_link_libraries(itch_fuzz PRIVATE lobwire_itch_itchcpp lobwire_options)
target_compile_options(itch_fuzz PRIVATE -fsanitize=fuzzer)
target_link_options(itch_fuzz PRIVATE -fsanitize=fuzzer)

add_executable(itch_book_fuzz itch_book_fuzz.cpp)
target_link_libraries(itch_book_fuzz PRIVATE lobwire::itch lobwire_options)
target_include_directories(itch_book_fuzz PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_compile_options(itch_book_fuzz PRIVATE -fsanitize=fuzzer)
target_link_options(itch_book_fuzz PRIVATE -fsanitize=fuzzer)
