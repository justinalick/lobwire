#include <lobwire/version.hpp>

#include <gtest/gtest.h>

TEST(Version, IsDevelopmentVersionOfV01) {
  static_assert(!lobwire::version.empty());
  EXPECT_EQ(lobwire::version, "0.1.0-dev");
}
