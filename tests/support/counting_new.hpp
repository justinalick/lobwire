#pragma once
#include <cstdint>
namespace lobwire::testing {
// Number of global operator new calls so far (counting_new.cpp).
std::uint64_t allocation_count() noexcept;
}  // namespace lobwire::testing
