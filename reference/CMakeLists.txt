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
