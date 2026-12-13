#pragma once

// Cycle-counter clock for the latency harness (issue #17).
//
// x86-64: RDTSC, fenced with LFENCE on both sides so the read cannot move
//   earlier or later than the surrounding loads (Intel SDM vol. 2, RDTSC:
//   "LFENCE ... before and after RDTSC"). The fences cost tens of cycles and
//   are part of every measured round trip; that cost is constant and is
//   reported with the results rather than subtracted.
//   Usable only with an invariant TSC (CPUID 0x80000007 EDX bit 8): the
//   counter then ticks at a constant rate across P-states and C-states.
//
// AArch64: CNTVCT_EL0 (the generic timer's virtual count), preceded by ISB so
//   the read is not executed early. Constant frequency by architecture,
//   reported by CNTFRQ_EL0. On Apple Silicon this has been reported at 24 MHz
//   (about 41.7 ns per tick; to verify on the target machine), which bounds
//   the resolution of every sample there.

#include <cstdint>
#include <ctime>

#if defined(__x86_64__)
#include <cpuid.h>
#include <x86intrin.h>
#endif

namespace lobwire::latency {

#if defined(__x86_64__)

inline std::uint64_t ticks() noexcept {
  _mm_lfence();
  const std::uint64_t t = __rdtsc();
  _mm_lfence();
  return t;
}

inline bool invariant_counter() noexcept {
  unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
  if (__get_cpuid_max(0x80000000u, nullptr) < 0x80000007u) return false;
  __cpuid(0x80000007u, eax, ebx, ecx, edx);
  return (edx & (1u << 8)) != 0;
}

inline bool running_under_hypervisor() noexcept {
  unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
  __cpuid(1u, eax, ebx, ecx, edx);
  return (ecx & (1u << 31)) != 0;
}

inline const char* counter_name() noexcept { return "rdtsc (lfence-fenced)"; }

// Architectural counter frequency is not reported on x86; calibrate instead.
inline std::uint64_t architectural_hz() noexcept { return 0; }

#elif defined(__aarch64__)

inline std::uint64_t ticks() noexcept {
  std::uint64_t t;
  asm volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(t) : : "memory");
  return t;
}

// The generic timer runs at a constant rate by architecture.
inline bool invariant_counter() noexcept { return true; }
inline bool running_under_hypervisor() noexcept { return false; }  // not detectable here
inline const char* counter_name() noexcept { return "cntvct_el0 (isb)"; }

inline std::uint64_t architectural_hz() noexcept {
  std::uint64_t f;
  asm volatile("mrs %0, cntfrq_el0" : "=r"(f));
  return f;
}

#else
#error "lobwire latency harness supports x86-64 and AArch64 only"
#endif

inline std::uint64_t monotonic_raw_ns() noexcept {
  timespec ts{};
#if defined(CLOCK_MONOTONIC_RAW)
  clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
#else
  clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
  return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ull +
         static_cast<std::uint64_t>(ts.tv_nsec);
}

struct Calibration {
  double ticks_per_ns = 0;
  std::uint64_t architectural_hz = 0;  // 0 if not reported
  double resolution_ns = 0;            // one tick
};

// Measures ticks per nanosecond against CLOCK_MONOTONIC_RAW over `ms`
// milliseconds. Raw is used because it is not slewed by NTP.
inline Calibration calibrate(unsigned ms = 250) noexcept {
  const std::uint64_t n0 = monotonic_raw_ns();
  const std::uint64_t t0 = ticks();
  std::uint64_t n1 = n0;
  while (n1 - n0 < ms * 1'000'000ull) n1 = monotonic_raw_ns();
  const std::uint64_t t1 = ticks();
  Calibration c;
  c.ticks_per_ns = static_cast<double>(t1 - t0) / static_cast<double>(n1 - n0);
  c.architectural_hz = architectural_hz();
  c.resolution_ns = 1.0 / c.ticks_per_ns;
  return c;
}

}  // namespace lobwire::latency
