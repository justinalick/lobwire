# Reference implementations that lobwire is checked and benchmarked against.
# Not part of the lobwire library.

# simdjson On Demand implementation of the Hyperliquid parser contract.
add_library(lobwire_hl_simdjson STATIC hl_simdjson.cpp)
target_include_directories(lobwire_hl_simdjson PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(lobwire_hl_simdjson PUBLIC lobwire::hl simdjson::simdjson PRIVATE lobwire_options)

# sbe-tool generated C++ (cmake/BinanceSbeTool.cmake) behind the
# lobwire::binance::decode contract.
add_library(lobwire_binance_sbetool STATIC binance_sbetool.cpp)
target_include_directories(lobwire_binance_sbetool PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(lobwire_binance_sbetool PUBLIC lobwire::binance PRIVATE lobwire_sbe_generated lobwire_options)

# The same wrapper over the SBE_NO_BOUNDS_CHECK build (decode_sbetool_unchecked).
# Benchmark-only unsafe ceiling; never a differential or fuzz reference.
add_library(lobwire_binance_sbetool_unchecked STATIC binance_sbetool.cpp)
target_include_directories(lobwire_binance_sbetool_unchecked PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(lobwire_binance_sbetool_unchecked PRIVATE LOBWIRE_SBETOOL_UNCHECKED=1)
target_link_libraries(lobwire_binance_sbetool_unchecked PUBLIC lobwire::binance
                      PRIVATE lobwire_sbe_generated_unchecked lobwire_options)

# bbalouki/itchcpp's eager parser and message definitions, compiled from the
# fetched sources (cmake/Dependencies.cmake). Third-party code: no lobwire
# warning flags.
add_library(itchcpp_upstream STATIC ${itchcpp_SOURCE_DIR}/src/parser.cpp
                                    ${itchcpp_SOURCE_DIR}/src/messages.cpp
                                    ${itchcpp_SOURCE_DIR}/src/book/l3_book.cpp
                                    ${itchcpp_SOURCE_DIR}/src/book/book_manager.cpp)
target_include_directories(itchcpp_upstream SYSTEM PUBLIC ${itchcpp_SOURCE_DIR}/include)
target_compile_features(itchcpp_upstream PUBLIC cxx_std_20)

# itchcpp behind lobwire's ITCH structs: differential reference.
add_library(lobwire_itch_itchcpp STATIC itch_itchcpp.cpp)
target_include_directories(lobwire_itch_itchcpp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(lobwire_itch_itchcpp PUBLIC lobwire::itch PRIVATE itchcpp_upstream lobwire_options)

# itchcpp's full-market book (BookManager over L3Book) behind a small
# lobwire-shaped interface: v0.5 book differential and sample-file check.
add_library(lobwire_itch_book_itchcpp STATIC itch_book_itchcpp.cpp)
target_include_directories(lobwire_itch_book_itchcpp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(lobwire_itch_book_itchcpp PUBLIC lobwire::itch PRIVATE itchcpp_upstream lobwire_options)
