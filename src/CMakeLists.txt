add_library(lobwire INTERFACE)
add_library(lobwire::lobwire ALIAS lobwire)
target_include_directories(lobwire INTERFACE ${PROJECT_SOURCE_DIR}/include)
target_compile_features(lobwire INTERFACE cxx_std_20)

# v0.2 Hyperliquid websocket market data parser.
add_library(lobwire_hl STATIC hl/parser.cpp)
add_library(lobwire::hl ALIAS lobwire_hl)
target_link_libraries(lobwire_hl PUBLIC lobwire::lobwire PRIVATE lobwire_options)
