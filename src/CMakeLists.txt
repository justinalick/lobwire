add_library(lobwire INTERFACE)
add_library(lobwire::lobwire ALIAS lobwire)
target_include_directories(lobwire INTERFACE ${PROJECT_SOURCE_DIR}/include)
target_compile_features(lobwire INTERFACE cxx_std_20)

# v0.2 Hyperliquid websocket market data parser.
add_library(lobwire_hl STATIC hl/parser.cpp)
add_library(lobwire::hl ALIAS lobwire_hl)
target_link_libraries(lobwire_hl PUBLIC lobwire::lobwire PRIVATE lobwire_options lobwire_strict)

# v0.3 Binance spot SBE market data decoder.
add_library(lobwire_binance STATIC binance/decoder.cpp)
add_library(lobwire::binance ALIAS lobwire_binance)
target_link_libraries(lobwire_binance PUBLIC lobwire::lobwire PRIVATE lobwire_options lobwire_strict)

# Compiles every public header, and instantiates the header-only ring, under
# the strict warnings. Nothing links it; building it is the check.
add_library(lobwire_header_check OBJECT header_check.cpp)
target_link_libraries(lobwire_header_check PRIVATE lobwire::lobwire lobwire_options lobwire_strict)
