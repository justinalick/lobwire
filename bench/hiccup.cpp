// Hiccup test (docs/HARDWARE.md, "Hiccup test").
//
// A thread, optionally pinned, reads CLOCK_MONOTONIC in a tight loop and
// counts gaps between consecutive reads. A gap is time the thread did not run:
// a timer tick, an interrupt, SMI, or a hypervisor taking the core. This bounds
// what the latency harness can observe at the tail on the same core.
//
// Usage: lobwire_hiccup [--cpu N] [--seconds S]

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string_view>

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

namespace {
std::uint64_t now_ns() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ull +
         static_cast<std::uint64_t>(ts.tv_nsec);
}
}  // namespace

int main(int argc, char** argv) {
  int cpu = -1;
  double seconds = 20;
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--cpu" && i + 1 < argc) cpu = std::atoi(argv[++i]);
    else if (a == "--seconds" && i + 1 < argc) seconds = std::strtod(argv[++i], nullptr);
    else {
      std::fprintf(stderr, "usage: lobwire_hiccup [--cpu N] [--seconds S]\n");
      return 2;
    }
  }
  bool pinned = false;
#if defined(__linux__)
  if (cpu >= 0) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pinned = pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
  }
#endif
  const std::uint64_t end = now_ns() + static_cast<std::uint64_t>(seconds * 1e9);
  std::uint64_t prev = now_ns();
  std::uint64_t ge1us = 0, ge10us = 0, ge100us = 0, ge1ms = 0, max_gap = 0, reads = 0;
  while (prev < end) {
    const std::uint64_t t = now_ns();
    const std::uint64_t gap = t - prev;
    prev = t;
    ++reads;
    if (gap >= 1'000) ++ge1us;
    if (gap >= 10'000) ++ge10us;
    if (gap >= 100'000) ++ge100us;
    if (gap >= 1'000'000) ++ge1ms;
    if (gap > max_gap) max_gap = gap;
  }
  std::printf("cpu=%d pinned=%s seconds=%.1f reads=%llu gaps_ge_1us=%llu gaps_ge_10us=%llu "
              "gaps_ge_100us=%llu gaps_ge_1ms=%llu max_gap_ns=%llu\n",
              cpu, pinned ? "yes" : "no", seconds, static_cast<unsigned long long>(reads),
              static_cast<unsigned long long>(ge1us), static_cast<unsigned long long>(ge10us),
              static_cast<unsigned long long>(ge100us), static_cast<unsigned long long>(ge1ms),
              static_cast<unsigned long long>(max_gap));
  return 0;
}
