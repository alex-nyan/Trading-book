#pragma once
// Portable high-resolution timer with a single calibration at startup.
//
//   x86-64        : rdtscp (serializing-ish; reads TSC + cpuid of core). TSC
//                   frequency is calibrated against CLOCK_MONOTONIC_RAW.
//   Apple Silicon : mach_absolute_time(); ticks -> ns via mach_timebase_info.
//                   NOTE: the ARM timebase runs at ~24 MHz (~41.6 ns/tick), so
//                   per-message service times of a few ns are BELOW resolution
//                   here. This platform is for correctness + throughput; the
//                   per-op tail histogram is produced on x86-64 Linux with
//                   rdtscp. This is called out in the README, not hidden.
//   fallback      : clock_gettime(CLOCK_MONOTONIC_RAW), already in ns.
//
// Also measures timer read overhead so the harness can subtract it.
#include <cstdint>
#include <ctime>
#include <algorithm>

#if defined(__x86_64__)
#include <x86intrin.h>
#elif defined(__APPLE__)
#include <mach/mach_time.h>
#endif

namespace itch {

[[gnu::always_inline]] inline uint64_t now_ticks() noexcept {
#if defined(__x86_64__)
  unsigned aux;
  return __rdtscp(&aux);
#elif defined(__APPLE__)
  return mach_absolute_time();
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + ts.tv_nsec;
#endif
}

inline uint64_t mono_ns() noexcept {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + ts.tv_nsec;
}

class Timer {
 public:
  Timer() { calibrate(); }

  double ns_per_tick() const { return ns_per_tick_; }
  double ticks_to_ns(uint64_t t) const { return t * ns_per_tick_; }

  // Minimum cost of a back-to-back now_ticks() pair, in ticks. Subtract this
  // from each measured interval to isolate the code under test.
  uint64_t overhead_ticks() const { return overhead_ticks_; }
  double overhead_ns() const { return overhead_ticks_ * ns_per_tick_; }

  const char* backend() const {
#if defined(__x86_64__)
    return "rdtscp";
#elif defined(__APPLE__)
    return "mach_absolute_time";
#else
    return "clock_gettime(MONOTONIC_RAW)";
#endif
  }

 private:
  void calibrate() {
#if defined(__x86_64__)
    // Pin TSC hz to the monotonic clock over a short interval.
    uint64_t t0 = now_ticks();
    uint64_t n0 = mono_ns();
    uint64_t target = n0 + 50000000ull;  // 50 ms
    uint64_t n1;
    do {
      n1 = mono_ns();
    } while (n1 < target);
    uint64_t t1 = now_ticks();
    ns_per_tick_ = double(n1 - n0) / double(t1 - t0);
#elif defined(__APPLE__)
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    ns_per_tick_ = double(tb.numer) / double(tb.denom);
#else
    ns_per_tick_ = 1.0;  // already nanoseconds
#endif
    measure_overhead();
  }

  void measure_overhead() {
    uint64_t best = ~0ull;
    for (int r = 0; r < 1000; ++r) {
      uint64_t a = now_ticks();
      uint64_t b = now_ticks();
      best = std::min(best, b - a);
    }
    overhead_ticks_ = best;
  }

  double ns_per_tick_ = 1.0;
  uint64_t overhead_ticks_ = 0;
};

}  // namespace itch
