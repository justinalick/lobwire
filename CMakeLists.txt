cmake_minimum_required(VERSION 3.24)

project(lobwire VERSION 0.3.1 LANGUAGES CXX)

# Build type. Release is the default for single-config generators because
# benchmarks are meaningless in Debug.
set(LOBWIRE_BUILD_TYPES Release RelWithDebInfo Debug)
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
if(CMAKE_BUILD_TYPE AND NOT CMAKE_BUILD_TYPE IN_LIST LOBWIRE_BUILD_TYPES)
  message(FATAL_ERROR
    "Unsupported CMAKE_BUILD_TYPE '${CMAKE_BUILD_TYPE}'. Use one of: ${LOBWIRE_BUILD_TYPES}")
endif()
set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS ${LOBWIRE_BUILD_TYPES})

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(LOBWIRE_ASAN "Build with AddressSanitizer" OFF)
option(LOBWIRE_UBSAN "Build with UndefinedBehaviorSanitizer" OFF)
option(LOBWIRE_TSAN "Build with ThreadSanitizer (not compatible with ASan)" OFF)
option(LOBWIRE_NATIVE "Compile with -march=native (results not portable)" OFF)
option(LOBWIRE_BUILD_TESTS "Build unit tests" ON)
option(LOBWIRE_BUILD_BENCH "Build benchmarks" ON)
option(LOBWIRE_FUZZ "Build libFuzzer targets (Clang only)" OFF)

if(LOBWIRE_TSAN AND LOBWIRE_ASAN)
  message(FATAL_ERROR "LOBWIRE_TSAN and LOBWIRE_ASAN are mutually exclusive")
endif()

# Warning and sanitizer flags live on an INTERFACE target so they apply to
# lobwire's own targets only, not to third-party code from FetchContent.
add_library(lobwire_options INTERFACE)
target_compile_options(lobwire_options INTERFACE
  -Wall -Wextra -Wpedantic -Werror)

# Library code (src/ and the public headers) also builds with implicit
# narrowing and sign conversions as errors. Tests and benches do not yet.
add_library(lobwire_strict INTERFACE)
target_compile_options(lobwire_strict INTERFACE -Wconversion -Wsign-conversion)

set(LOBWIRE_SANITIZERS "")
if(LOBWIRE_ASAN)
  list(APPEND LOBWIRE_SANITIZERS address)
endif()
if(LOBWIRE_UBSAN)
  list(APPEND LOBWIRE_SANITIZERS undefined)
endif()
if(LOBWIRE_TSAN)
  list(APPEND LOBWIRE_SANITIZERS thread)
endif()
if(LOBWIRE_SANITIZERS)
  list(JOIN LOBWIRE_SANITIZERS "," LOBWIRE_SANITIZE_LIST)
  # Sanitizers must also instrument dependencies (TSan in particular reports
  # false positives on uninstrumented code), so these are global, not per-target.
  add_compile_options(-fsanitize=${LOBWIRE_SANITIZE_LIST} -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=${LOBWIRE_SANITIZE_LIST})
  if(LOBWIRE_UBSAN)
    add_compile_options(-fno-sanitize-recover=undefined)
  endif()
endif()

if(LOBWIRE_FUZZ)
  # Coverage instrumentation for every target, not only the fuzz executables:
  # libFuzzer is guided by edges in the code under test, which lives in
  # libraries (lobwire_hl, lobwire_binance, the references). Without this the
  # fuzzer sees only the harness's own few edges and mutates blind.
  add_compile_options(-fsanitize=fuzzer-no-link)
endif()

if(LOBWIRE_NATIVE)
  add_compile_options(-march=native)
endif()

include(cmake/Dependencies.cmake)

add_subdirectory(src)
if(LOBWIRE_BUILD_TESTS OR LOBWIRE_BUILD_BENCH OR LOBWIRE_FUZZ)
  add_subdirectory(reference)
endif()
if(LOBWIRE_FUZZ)
  add_subdirectory(fuzz)
endif()
add_subdirectory(stress)

if(LOBWIRE_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

if(LOBWIRE_BUILD_BENCH)
  add_subdirectory(bench)
endif()
