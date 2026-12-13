// Hot-path allocation test (issue #12).
//
// Replaces the global allocation functions with counting versions and fails
// if any allocation happens while push/pop run. Lives in its own executable
// because replacing operator new is program-wide.
//
// Only the forms that do real work are replaced; the C++ standard library
// implements the array and nothrow forms in terms of these (verified for
// libstdc++ and libc++ new_op.cc), so every operator new reaches a counter.
// malloc is not counted: the ring never calls it, and counting it would need
// interposition that conflicts with the sanitizers.

#include <lobwire/spsc_ring.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <new>

namespace {
std::atomic<std::uint64_t> g_allocations{0};

void* counted_alloc(std::size_t n, std::size_t align) {
  g_allocations.fetch_add(1, std::memory_order_relaxed);
  if (n == 0) n = 1;
  void* p = nullptr;
  if (align <= alignof(std::max_align_t)) {
    p = std::malloc(n);
  } else {
    // aligned_alloc requires size to be a multiple of alignment.
    n = (n + align - 1) / align * align;
    p = std::aligned_alloc(align, n);
  }
  if (p == nullptr) throw std::bad_alloc();
  return p;
}
}  // namespace

void* operator new(std::size_t n) { return counted_alloc(n, 0); }
void* operator new(std::size_t n, std::align_val_t a) {
  return counted_alloc(n, static_cast<std::size_t>(a));
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }

namespace {

struct Payload {
  std::uint64_t seq;
  std::uint64_t pad[7];
};

template <typename Ring, typename Make>
std::uint64_t AllocationsDuringPushPop(Ring& q, Make make, int iterations) {
  const std::uint64_t before = g_allocations.load(std::memory_order_relaxed);
  // ---- measured region: hot path only ----
  for (int i = 0; i < iterations; ++i) {
    while (q.try_push(make(i))) {
    }
    auto* p = q.front();
    while (p != nullptr) {
      q.pop();
      p = q.front();
    }
  }
  // ---- end measured region ----
  return g_allocations.load(std::memory_order_relaxed) - before;
}

TEST(SpscRingAlloc, CounterSeesAllocations) {
  // Guards against the replacement silently not being linked in.
  const std::uint64_t before = g_allocations.load();
  auto p = std::make_unique<int>(1);
  EXPECT_GT(g_allocations.load(), before);
}

TEST(SpscRingAlloc, NoAllocationOnPushPopTrivialType) {
  auto q = std::make_unique<lobwire::SpscRing<std::uint64_t, 1024>>();  // setup may allocate
  EXPECT_EQ(AllocationsDuringPushPop(*q, [](int i) { return std::uint64_t(i); }, 100), 0u);
}

TEST(SpscRingAlloc, NoAllocationOnPushPopCacheLinePayload) {
  auto q = std::make_unique<lobwire::SpscRing<Payload, 64, 128>>();
  EXPECT_EQ(AllocationsDuringPushPop(*q, [](int i) { return Payload{std::uint64_t(i), {}}; }, 100),
            0u);
}

TEST(SpscRingAlloc, NoAllocationOnTryPop) {
  auto q = std::make_unique<lobwire::SpscRing<Payload, 8>>();
  const std::uint64_t before = g_allocations.load(std::memory_order_relaxed);
  Payload out{};
  for (std::uint64_t i = 0; i < 1000; ++i) {
    ASSERT_TRUE(q->try_push(Payload{i, {}}));
    ASSERT_TRUE(q->try_pop(out));
    ASSERT_EQ(out.seq, i);
  }
  EXPECT_EQ(g_allocations.load(std::memory_order_relaxed) - before, 0u);
}

}  // namespace
