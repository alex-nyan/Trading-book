#pragma once
// Latency capture + percentile reporting.
//
// For a bounded file replay we capture every per-message service time as a raw
// sample and compute EXACT percentiles by sorting offline -- the most accurate
// option when memory is not a constraint. On the Linux measurement box this is
// swapped for hdr_histogram_c (bounded memory, live capture); the CMake build
// wires that in. We deliberately do not roll our own bucketed histogram.
//
// Coordinated omission: it applies when you sample at a FIXED REQUEST RATE and
// a stall hides the latency of requests that pile up behind it. Pure
// replay-as-fast-as-possible measures per-op SERVICE time (start/stop around
// each op), where CO does not arise. When you drive replay at a target rate
// (--rate in bench), pass expected_interval_ns here and record_with_co()
// synthesizes the omitted samples (Gil Tene's correction).
#include <cstdint>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cmath>

namespace itch {

class LatencyStats {
 public:
  void reserve(size_t n) { samples_.reserve(n); }

  void record(double ns) { samples_.push_back(ns); }

  // Coordinated-omission correction for fixed-rate replay. If an op took longer
  // than the expected inter-arrival interval, backfill the requests that would
  // have queued behind it.
  void record_with_co(double ns, double expected_interval_ns) {
    samples_.push_back(ns);
    if (expected_interval_ns > 0 && ns > expected_interval_ns) {
      for (double v = ns - expected_interval_ns; v > 0; v -= expected_interval_ns)
        samples_.push_back(v);
    }
  }

  size_t count() const { return samples_.size(); }

  double percentile(double p) const {
    if (sorted_.empty()) return 0.0;
    double rank = p / 100.0 * (sorted_.size() - 1);
    size_t lo = static_cast<size_t>(std::floor(rank));
    size_t hi = static_cast<size_t>(std::ceil(rank));
    double frac = rank - lo;
    return sorted_[lo] * (1.0 - frac) + sorted_[hi] * frac;
  }

  double mean() const {
    if (samples_.empty()) return 0.0;
    double s = 0;
    for (double v : samples_) s += v;
    return s / samples_.size();
  }
  double min() const { return sorted_.empty() ? 0.0 : sorted_.front(); }
  double max() const { return sorted_.empty() ? 0.0 : sorted_.back(); }

  void finalize() {
    sorted_ = samples_;
    std::sort(sorted_.begin(), sorted_.end());
  }

  void report(const char* label) {
    finalize();
    std::printf("  %-14s n=%zu\n", label, count());
    std::printf("    min      %8.1f ns\n", min());
    std::printf("    p50      %8.1f ns\n", percentile(50));
    std::printf("    mean     %8.1f ns\n", mean());
    std::printf("    p90      %8.1f ns\n", percentile(90));
    std::printf("    p99      %8.1f ns\n", percentile(99));
    std::printf("    p99.9    %8.1f ns\n", percentile(99.9));
    std::printf("    p99.99   %8.1f ns\n", percentile(99.99));
    std::printf("    max      %8.1f ns\n", max());
  }

 private:
  std::vector<double> samples_;
  std::vector<double> sorted_;
};

}  // namespace itch
