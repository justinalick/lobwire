#include <lobwire/spsc_ring.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <string>

namespace {

using lobwire::SpscRing;

// ---------------------------------------------------------------------------
// Compile-time contract (issue #3, #11)
// ---------------------------------------------------------------------------

template <typename T, std::size_t N>
concept Instantiable = requires { typename SpscRing<T, N>; };

template <typename T, std::size_t N, std::size_t P>
concept InstantiableWithPad = requires { typename SpscRing<T, N, P>; };

static_assert(Instantiable<int, 1>);
static_assert(Instantiable<int, 2>);
static_assert(Instantiable<int, 1024>);
static_assert(!Instantiable<int, 0>, "zero capacity must be rejected");
static_assert(!Instantiable<int, 3>, "non-power-of-two capacity must be rejected");
static_assert(!Instantiable<int, 1000>, "non-power-of-two capacity must be rejected");
static_assert(InstantiableWithPad<int, 8, 128>);
static_assert(!InstantiableWithPad<int, 8, 96>, "padding must be a power of two");
static_assert(!InstantiableWithPad<int, 8, 4>, "padding smaller than an index is rejected");

// Layout: each index group sits on its own PadBytes block.
#if defined(__x86_64__) || defined(_M_X64)
static_assert(lobwire::kDefaultPadBytes == 128, "x86-64 default is 128 (adjacent-line pairs)");
#else
static_assert(lobwire::kDefaultPadBytes == 64);
#endif
static_assert(alignof(SpscRing<int, 8>) == lobwire::kDefaultPadBytes);
static_assert(alignof(SpscRing<int, 8, 64>) == 64);
static_assert(alignof(SpscRing<int, 8, 128>) == 128);
static_assert(sizeof(SpscRing<char, 1, 64>) % 64 == 0);
static_assert(sizeof(SpscRing<char, 1, 128>) % 128 == 0);
// 4 index blocks + at least one block of slots.
static_assert(sizeof(SpscRing<char, 1, 64>) >= 5 * 64);

// ---------------------------------------------------------------------------
// Empty and full (issue #10)
// ---------------------------------------------------------------------------

TEST(SpscRing, NewRingIsEmpty) {
  SpscRing<int, 4> q;
  int out = -1;
  EXPECT_TRUE(q.empty());
  EXPECT_EQ(q.size_approx(), 0u);
  EXPECT_EQ(q.front(), nullptr);
  EXPECT_FALSE(q.try_pop(out));
  EXPECT_EQ(out, -1);
  EXPECT_EQ(q.capacity(), 4u);
}

template <std::size_t N>
void ExpectExactlyCapacityPushes() {
  auto q = std::make_unique<SpscRing<std::uint64_t, N>>();
  for (std::uint64_t i = 0; i < N; ++i) {
    ASSERT_TRUE(q->try_push(i)) << "push " << i << " of " << N;
  }
  EXPECT_FALSE(q->try_push(std::uint64_t{999}));
  EXPECT_EQ(q->size_approx(), N);
  // Popping one frees exactly one slot.
  std::uint64_t out = 0;
  ASSERT_TRUE(q->try_pop(out));
  EXPECT_EQ(out, 0u);
  EXPECT_TRUE(q->try_push(std::uint64_t{N}));
  EXPECT_FALSE(q->try_push(std::uint64_t{999}));
}

TEST(SpscRing, FullAfterExactlyCapacityPushes) {
  ExpectExactlyCapacityPushes<1>();
  ExpectExactlyCapacityPushes<2>();
  ExpectExactlyCapacityPushes<64>();
  ExpectExactlyCapacityPushes<1024>();
}

// ---------------------------------------------------------------------------
// FIFO across many wraparounds (issue #10)
// ---------------------------------------------------------------------------

template <std::size_t N>
void ExpectFifoAcrossWraps() {
  auto q = std::make_unique<SpscRing<std::uint64_t, N>>();
  std::uint64_t next_push = 0;
  std::uint64_t next_pop = 0;
  const std::uint64_t total = 100 * N + 7;
  // Vary the batch size so the read and write positions drift relative to
  // each other and every slot is visited at every fill level.
  std::uint64_t batch = 1;
  while (next_pop < total) {
    for (std::uint64_t i = 0; i < batch && next_push < total; ++i) {
      if (!q->try_push(next_push)) break;
      ++next_push;
    }
    for (std::uint64_t i = 0; i < (batch + 1) / 2; ++i) {
      std::uint64_t v = 0;
      if (!q->try_pop(v)) break;
      ASSERT_EQ(v, next_pop);
      ++next_pop;
    }
    batch = batch % (N + 2) + 1;
    if (next_push == total) {
      std::uint64_t v = 0;
      while (q->try_pop(v)) {
        ASSERT_EQ(v, next_pop);
        ++next_pop;
      }
    }
  }
  EXPECT_EQ(next_pop, total);
  EXPECT_TRUE(q->empty());
}

TEST(SpscRing, FifoAcrossManyWraparounds) {
  ExpectFifoAcrossWraps<1>();
  ExpectFifoAcrossWraps<2>();
  ExpectFifoAcrossWraps<8>();
  ExpectFifoAcrossWraps<64>();
}

TEST(SpscRing, FrontReadsInPlaceWithoutPopping) {
  SpscRing<int, 4> q;
  ASSERT_TRUE(q.try_push(7));
  ASSERT_TRUE(q.try_push(8));
  int* p = q.front();
  ASSERT_NE(p, nullptr);
  EXPECT_EQ(*p, 7);
  EXPECT_EQ(q.front(), p) << "front must be idempotent until pop";
  q.pop();
  ASSERT_NE(q.front(), nullptr);
  EXPECT_EQ(*q.front(), 8);
  q.pop();
  EXPECT_EQ(q.front(), nullptr);
}

// ---------------------------------------------------------------------------
// Counter wraparound at 2^64 (issue #10). Uses the test-only start-index
// constructor to begin just below UINT64_MAX.
// ---------------------------------------------------------------------------

template <std::size_t N>
void ExpectCorrectAcrossCounterWrap(std::uint64_t start) {
  auto q = std::make_unique<SpscRing<std::uint64_t, N>>(lobwire::spsc_start_index, start);
  EXPECT_TRUE(q->empty());
  std::uint64_t pushed = 0;
  std::uint64_t popped = 0;
  // Cross the wrap several times over with the ring at every fill level.
  for (int round = 0; round < 4; ++round) {
    while (q->try_push(pushed)) ++pushed;
    EXPECT_EQ(q->size_approx(), N);
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < N / 2 + 1 && q->try_pop(v); ++i) {
      ASSERT_EQ(v, popped);
      ++popped;
    }
  }
  std::uint64_t v = 0;
  while (q->try_pop(v)) {
    ASSERT_EQ(v, popped);
    ++popped;
  }
  EXPECT_EQ(popped, pushed);
  EXPECT_GT(pushed, N) << "test must push more than one ring's worth";
  EXPECT_TRUE(q->empty());
}

TEST(SpscRing, CorrectAcrossCounterWrapAtUint64Max) {
  constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
  ExpectCorrectAcrossCounterWrap<1>(kMax);
  ExpectCorrectAcrossCounterWrap<2>(kMax - 1);
  ExpectCorrectAcrossCounterWrap<8>(kMax - 3);
  ExpectCorrectAcrossCounterWrap<64>(kMax - 63);
  ExpectCorrectAcrossCounterWrap<64>(kMax - 10);
}

TEST(SpscRing, FullDetectedWhenWriteCounterHasWrappedButReadHasNot) {
  constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
  SpscRing<std::uint64_t, 4> q(lobwire::spsc_start_index, kMax - 1);
  // read_ = kMax - 1; after 4 pushes write_ = kMax + 3 = 2 (wrapped).
  for (std::uint64_t i = 0; i < 4; ++i) ASSERT_TRUE(q.try_push(i));
  EXPECT_FALSE(q.try_push(std::uint64_t{4}));
  EXPECT_EQ(q.size_approx(), 4u);
}

// ---------------------------------------------------------------------------
// Element lifetime (issue #11)
// ---------------------------------------------------------------------------

struct Counted {
  static inline int constructed = 0;
  static inline int destroyed = 0;
  static void reset() { constructed = destroyed = 0; }
  static int live() { return constructed - destroyed; }

  int value = 0;
  explicit Counted(int v) noexcept : value(v) { ++constructed; }
  Counted(const Counted& o) noexcept : value(o.value) { ++constructed; }
  Counted(Counted&& o) noexcept : value(o.value) { ++constructed; }
  Counted& operator=(const Counted&) noexcept = default;
  Counted& operator=(Counted&&) noexcept = default;
  ~Counted() { ++destroyed; }
};

TEST(SpscRing, EveryConstructedElementIsDestroyedExactlyOnce) {
  Counted::reset();
  {
    SpscRing<Counted, 8> q;
    for (int i = 0; i < 5; ++i) ASSERT_TRUE(q.try_emplace(i));
    EXPECT_EQ(Counted::live(), 5);
    q.pop();
    q.pop();
    EXPECT_EQ(Counted::live(), 3);
    {
      Counted out(-1);
      ASSERT_TRUE(q.try_pop(out));
      EXPECT_EQ(out.value, 2);
    }
    EXPECT_EQ(Counted::live(), 2);
    // Two elements remain; the destructor must destroy them.
  }
  EXPECT_EQ(Counted::live(), 0);
  EXPECT_EQ(Counted::constructed, Counted::destroyed);
}

TEST(SpscRing, DestructorDestroysElementsLeftAcrossWrap) {
  Counted::reset();
  {
    SpscRing<Counted, 4> q;
    for (int i = 0; i < 4; ++i) ASSERT_TRUE(q.try_emplace(i));
    q.pop();
    q.pop();
    q.pop();
    for (int i = 4; i < 7; ++i) ASSERT_TRUE(q.try_emplace(i));  // wraps
    EXPECT_EQ(Counted::live(), 4);
  }
  EXPECT_EQ(Counted::live(), 0);
}

TEST(SpscRing, FailedPushConstructsNothing) {
  Counted::reset();
  {
    SpscRing<Counted, 1> q;
    ASSERT_TRUE(q.try_emplace(1));
    const int before = Counted::constructed;
    EXPECT_FALSE(q.try_emplace(2));
    EXPECT_EQ(Counted::constructed, before);
  }
  EXPECT_EQ(Counted::live(), 0);
}

struct ThrowsOnConstruct {
  explicit ThrowsOnConstruct(bool do_throw) {
    if (do_throw) throw 42;
  }
};

TEST(SpscRing, ThrowingConstructorLeavesRingUnchanged) {
  SpscRing<ThrowsOnConstruct, 2> q;
  static_assert(!noexcept(q.try_emplace(true)));
  EXPECT_THROW((void)q.try_emplace(true), int);
  EXPECT_TRUE(q.empty());
  EXPECT_TRUE(q.try_emplace(false));
  EXPECT_EQ(q.size_approx(), 1u);
}

// ---------------------------------------------------------------------------
// Move-only and non-trivial T (issue #11)
// ---------------------------------------------------------------------------

TEST(SpscRing, MoveOnlyType) {
  SpscRing<std::unique_ptr<int>, 4> q;
  static_assert(noexcept(q.try_push(std::unique_ptr<int>{})));
  ASSERT_TRUE(q.try_push(std::make_unique<int>(1)));
  ASSERT_TRUE(q.try_emplace(new int(2)));
  std::unique_ptr<int> out;
  ASSERT_TRUE(q.try_pop(out));
  ASSERT_NE(out, nullptr);
  EXPECT_EQ(*out, 1);
  ASSERT_NE(q.front(), nullptr);
  EXPECT_EQ(**q.front(), 2);
  // Leave one element in the ring: the destructor must free it (ASan job
  // reports a leak otherwise).
}

TEST(SpscRing, NonTrivialTypeWithHeapStorage) {
  SpscRing<std::string, 2> q;
  const std::string longer_than_sso(100, 'x');
  ASSERT_TRUE(q.try_push(longer_than_sso));
  ASSERT_TRUE(q.try_push(std::string("short")));
  std::string out;
  ASSERT_TRUE(q.try_pop(out));
  EXPECT_EQ(out, longer_than_sso);
}

struct alignas(32) OverAligned {
  std::uint64_t v[4];
};

TEST(SpscRing, SlotsRespectAlignmentOfT) {
  SpscRing<OverAligned, 4> q;
  for (std::uint64_t i = 0; i < 4; ++i) ASSERT_TRUE(q.try_push(OverAligned{{i, i, i, i}}));
  for (std::uint64_t i = 0; i < 4; ++i) {
    OverAligned* p = q.front();
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(p) % alignof(OverAligned), 0u);
    EXPECT_EQ(p->v[3], i);
    q.pop();
  }
}

}  // namespace
