add_executable(lobwire_stress spsc_stress.cpp)
target_link_libraries(lobwire_stress PRIVATE lobwire::lobwire lobwire_options)
find_package(Threads REQUIRED)
target_link_libraries(lobwire_stress PRIVATE Threads::Threads)

# Short smoke run on every ctest invocation, including the CI TSan jobs.
# The full stress plan (10^9 items x 10 runs Release, 10^7 x 100 runs TSan)
# is run by scripts/run-stress.sh, not by ctest.
if(LOBWIRE_BUILD_TESTS)
  if(LOBWIRE_TSAN)
    set(_items 200000)
  else()
    set(_items 2000000)
  endif()
  add_test(NAME spsc_stress_smoke
           COMMAND lobwire_stress --items ${_items} --runs 2 --capacity all
                   --payload all --delay all --seed 1)
endif()
