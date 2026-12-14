#include <lobwire/version.hpp>

#include <gtest/gtest.h>

#include <string>

// LOBWIRE_PROJECT_VERSION is project(VERSION) from CMakeLists.txt.
TEST(Version, MatchesCMakeProjectVersion) {
  static_assert(!lobwire::version.empty());
  const std::string cmake = LOBWIRE_PROJECT_VERSION;
  const std::string header{lobwire::version};
  EXPECT_TRUE(header == cmake || header == cmake + "-dev")
      << "version.hpp says " << header << ", CMakeLists.txt says " << cmake;
}
