// Phase 2 measurement harness. Produces the per-message latency distribution
// for the optimized book, plus end-to-end throughput.
//
// Discipline (see Gil Tene, "How NOT to Measure Latency"):
//   * full distribution, never a single average
//   * calibrated timer, and the timer's own overhead measured and subtracted
//   * warm-up region excluded from the recorded samples
//   * core pinning on Linux (sched_setaffinity); reported, not assumed
//   * optional fixed-rate mode with coordinated-omission correction (--rate)
//
// PLATFORM NOTE: on Apple Silicon the timebase is ~24 MHz (~41 ns resolution),
// so single-op service times of a few ns are BELOW the timer floor and the
// per-op histogram quantizes. The honest Mac metrics are throughput and mean
// ns/msg. The per-op tail (p99.9/max in ns) is the deferred x86-64 Linux pass
// with rdtscp + perf. This tool is written so that pass is a recompile, not a
// rewrite.
//
//   bench itch_sample.bin [--cpu N] [--warmup 200000] [--rate MSGS_PER_SEC]
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include "itch/mapped_file.hpp"
#include "itch/parser.hpp"
#include "itch/book_fast.hpp"
#include "itch/timer.hpp"
#include "itch/hist.hpp"

#if defined(__linux__)
#include <sched.h>
#endif

using namespace itch;

namespace {

bool pin_to_core(int cpu, const char*& how) {
#if defined(__linux__)
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  if (sched_setaffinity(0, sizeof(set), &set) == 0) {
    how = "sched_setaffinity";
    return true;
  }
  how = "sched_setaffinity FAILED";
  return false;
#else
  (void)cpu;
  how = "unavailable on this OS (no hard affinity; recorded, not applied)";
  return false;
#endif
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr,
                 "usage: %s <itch_file> [--cpu N] [--warmup N] [--rate MSGS/S]\n",
                 argv[0]);
    return 2;
  }
  std::string path = argv[1];
  int cpu = -1;
  long warmup = 200000;
  double rate = 0.0;
  int only_locate = -1;  // -1 = all symbols; else restrict to one (dense flat book)
  for (int i = 2; i < argc; ++i) {
    std::string a = argv[i];
    auto val = [&]() { return (i + 1 < argc) ? argv[++i] : ""; };
    if (a == "--cpu") cpu = std::atoi(val());
    else if (a == "--warmup") warmup = std::atol(val());
    else if (a == "--rate") rate = std::atof(val());
    else if (a == "--locate") only_locate = std::atoi(val());
    else { std::fprintf(stderr, "unknown arg %s\n", a.c_str()); return 2; }
  }

  const char* pin_how = "not requested";
  bool pinned = false;
  if (cpu >= 0) pinned = pin_to_core(cpu, pin_how);

  MappedFile file(path);

  // Pre-decode framing so the measured loop times only the book engine.
  std::vector<std::pair<const unsigned char*, uint16_t>> msgs;
  msgs.reserve(1 << 20);
  for_each_message(file.data(), file.size(), [&](const unsigned char* m, uint16_t len) {
    if (only_locate >= 0 && m[0] != 'S' && m[0] != 'R' &&
        msg_locate(m) != (uint16_t)only_locate)
      return;  // single-symbol replay: the flat array is dense, ~0 overflow
    msgs.emplace_back(m, len);
  });

  Timer timer;
  FastEngine book(1u << 21);  // pre-sized: no id-map rehash / pool grow while measured
  LatencyStats stats;
  stats.reserve(msgs.size());

  if (warmup > (long)msgs.size()) warmup = (long)msgs.size() / 2;
  const double ns_per_tick = timer.ns_per_tick();
  const int64_t overhead = (int64_t)timer.overhead_ticks();
  const double interval_ns = rate > 0 ? 1e9 / rate : 0.0;

  std::printf("=== measurement configuration ===\n");
  std::printf("  file               %s (%zu messages)\n", path.c_str(), msgs.size());
  std::printf("  timer backend      %s\n", timer.backend());
  std::printf("  ns/tick            %.4f\n", ns_per_tick);
  std::printf("  timer overhead     %.1f ns (%lld ticks)\n",
              timer.overhead_ns(), (long long)overhead);
  std::printf("  core pinning       cpu=%d  [%s]\n", cpu, pin_how);
  if (only_locate >= 0)
    std::printf("  symbol filter      locate=%d only (dense single-symbol book)\n", only_locate);
  std::printf("  warmup messages    %ld (excluded from samples)\n", warmup);
  if (rate > 0)
    std::printf("  paced rate         %.0f msg/s (%.1f ns interval, CO-corrected)\n",
                rate, interval_ns);
  std::fflush(stdout);

  uint64_t measured_begin = 0, measured_end = 0;
  uint64_t pace_origin = now_ticks();

  for (size_t i = 0; i < msgs.size(); ++i) {
    if (rate > 0) {  // pace to the target arrival time
      uint64_t due = pace_origin + (uint64_t)(i * interval_ns / ns_per_tick);
      while (now_ticks() < due) { /* busy-wait: intentional for latency work */ }
    }
    if ((long)i == warmup) measured_begin = now_ticks();

    uint64_t t0 = now_ticks();
    dispatch(msgs[i].first, msgs[i].second, book);
    uint64_t t1 = now_ticks();

    if ((long)i >= warmup) {
      int64_t d = (int64_t)(t1 - t0) - overhead;
      if (d < 0) d = 0;
      double ns = d * ns_per_tick;
      if (rate > 0)
        stats.record_with_co(ns, interval_ns);
      else
        stats.record(ns);
    }
  }
  measured_end = now_ticks();

  size_t measured_msgs = msgs.size() - (size_t)warmup;
  double measured_ns = (measured_end - measured_begin) * ns_per_tick;

  std::printf("\n=== per-message service time (optimized book) ===\n");
  stats.report("dispatch");

  std::printf("\n=== throughput (measured region) ===\n");
  std::printf("  messages           %zu\n", measured_msgs);
  std::printf("  wall time          %.3f ms\n", measured_ns / 1e6);
  std::printf("  mean               %.1f ns/msg\n", measured_ns / measured_msgs);
  std::printf("  throughput         %.2f M msg/s\n",
              measured_msgs / measured_ns * 1e3);  // msg/ns * 1e3 = million msg/s
  std::printf("  book anomalies     misses=%llu over_reduce=%llu live=%zu\n",
              (unsigned long long)book.misses(), (unsigned long long)book.over_reduces(),
              book.live_orders());
  std::printf("  overflow-map adds  %llu (far-from-touch levels: stubs / drift)\n",
              (unsigned long long)book.far_adds());

#if defined(__APPLE__)
  std::printf(
      "\nNOTE: mach timebase resolution (~%.0f ns) exceeds a single book op, so\n"
      "the per-op ns percentiles above are timer-quantized. Trust throughput /\n"
      "mean here; run this binary on x86-64 Linux (rdtscp) for the per-op tail.\n",
      ns_per_tick);
#endif
  (void)pinned;
  return 0;
}
