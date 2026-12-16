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

# v0.4 Nasdaq TotalView-ITCH 5.0 parser. Decode and replay are header-only
# (so the handler inlines); the library holds the non-hot-path pieces.
add_library(lobwire_itch STATIC itch/itch.cpp itch/book.cpp)
add_library(lobwire::itch ALIAS lobwire_itch)
target_link_libraries(lobwire_itch PUBLIC lobwire::lobwire PRIVATE lobwire_options lobwire_strict)

# v0.5 replay transport: lobwire datagrams over UDP (Linux).
add_library(lobwire_feed STATIC feed/udp.cpp)
add_library(lobwire::feed ALIAS lobwire_feed)
target_link_libraries(lobwire_feed PUBLIC lobwire::lobwire PRIVATE lobwire_options lobwire_strict)

# Compiles every public header, and instantiates the header-only ring, under
# the strict warnings. Nothing links it; building it is the check.
add_library(lobwire_header_check OBJECT header_check.cpp)
target_link_libraries(lobwire_header_check PRIVATE lobwire::lobwire lobwire_options lobwire_strict)
