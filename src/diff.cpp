// Phase 2 correctness gate: run the naive reference book and the optimized book
// over the same input and prove they agree EXACTLY, message by message.
//
// After every book-mutating message we compare, for the symbol that message
// touched: best bid, best ask, and the full sorted set of (price, side, total)
// price levels. The first divergence is printed with context and the run stops
// nonzero. If the whole file replays with zero divergences, the optimized book
// is a faithful reconstruction.
//
//   diff itch_sample.bin
#include <cstdint>
#include <cstdio>
#include <vector>
#include "itch/mapped_file.hpp"
#include "itch/parser.hpp"
#include "itch/book_naive.hpp"
#include "itch/book_fast.hpp"

using namespace itch;

namespace {
void dump(const char* tag, const std::vector<LevelRec>& v) {
  std::printf("  %s (%zu levels):\n", tag, v.size());
  size_t shown = 0;
  for (const auto& l : v) {
    std::printf("    %c px=%u shares=%llu\n", l.side, l.price, (unsigned long long)l.total);
    if (++shown == 200) { std::printf("    ...\n"); break; }
  }
}
}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr,
                 "usage: %s <itch_file> [--full-stride N]\n"
                 "  best bid/ask are compared after EVERY message; the full level\n"
                 "  set is compared every N messages (default 1 = exact) and at end.\n"
                 "  Use a larger N on very large files where a symbol's occupied tick\n"
                 "  span makes per-message full snapshots slow.\n",
                 argv[0]);
    return 2;
  }
  long full_stride = 1;
  for (int i = 2; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--full-stride" && i + 1 < argc) full_stride = std::atol(argv[++i]);
  }
  MappedFile file(argv[1]);
  NaiveEngine ref;
  FastEngine fast;

  std::vector<LevelRec> a, b;
  uint64_t idx = 0;
  uint16_t max_loc = 0;
  bool mismatch = false;

  for_each_message(file.data(), file.size(), [&](const unsigned char* m, uint16_t len) {
    if (mismatch) return;
    ++idx;
    dispatch(m, len, ref);
    dispatch(m, len, fast);

    if (m[0] == 'S' || m[0] == 'R') return;
    uint16_t loc = msg_locate(m);
    if (loc > max_loc) max_loc = loc;

    int64_t rb = ref.best_bid(loc), fb = fast.best_bid(loc);
    int64_t ra = ref.best_ask(loc), fa = fast.best_ask(loc);
    bool do_full = (full_stride <= 1) || (idx % (uint64_t)full_stride == 0);
    if (do_full) {
      ref.snapshot(loc, a);
      fast.snapshot(loc, b);
    } else {
      a.clear();
      b.clear();
    }

    if (rb != fb || ra != fa || a != b) {
      mismatch = true;
      std::printf("DIVERGENCE at message #%llu type='%c' locate=%u\n",
                  (unsigned long long)idx, m[0], loc);
      std::printf("  best_bid  naive=%lld fast=%lld\n", (long long)rb, (long long)fb);
      std::printf("  best_ask  naive=%lld fast=%lld\n", (long long)ra, (long long)fa);
      dump("naive", a);
      dump("fast", b);
    }
  });

  if (mismatch) return 1;

  // Final exhaustive compare across EVERY symbol -- guarantees a strided run
  // cannot leave an undetected divergence resting in the book at end of file.
  for (uint32_t loc = 0; loc <= max_loc; ++loc) {
    ref.snapshot((uint16_t)loc, a);
    fast.snapshot((uint16_t)loc, b);
    if (ref.best_bid((uint16_t)loc) != fast.best_bid((uint16_t)loc) ||
        ref.best_ask((uint16_t)loc) != fast.best_ask((uint16_t)loc) || a != b) {
      std::printf("FINAL DIVERGENCE at locate=%u\n", loc);
      dump("naive", a);
      dump("fast", b);
      return 1;
    }
  }

  std::printf("MATCH: optimized book agrees with naive reference on all %llu messages\n",
              (unsigned long long)idx);
  std::printf("  reference live orders %zu, optimized live orders %zu\n",
              ref.live_orders(), fast.live_orders());
  return 0;
}
