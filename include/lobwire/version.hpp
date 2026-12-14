#pragma once

#include <string_view>

namespace lobwire {

// Keep in step with project(VERSION) in CMakeLists.txt; tests/version_test.cpp
// fails if they differ. "-dev" means main after the last tag (v0.3.0) and is
// dropped in the commit that is tagged.
inline constexpr std::string_view version = "0.3.1-dev";

} // namespace lobwire
