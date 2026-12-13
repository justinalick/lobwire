add_library(lobwire INTERFACE)
add_library(lobwire::lobwire ALIAS lobwire)
target_include_directories(lobwire INTERFACE ${PROJECT_SOURCE_DIR}/include)
target_compile_features(lobwire INTERFACE cxx_std_20)
