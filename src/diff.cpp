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
    if (++shown == 12) { std::printf("    ...\n"); break; }
  }
}
}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <itch_file>\n", argv[0]);
    return 2;
  }
  MappedFile file(argv[1]);
  NaiveEngine ref;
  FastEngine fast;

  std::vector<LevelRec> a, b;
  uint64_t idx = 0;
  bool mismatch = false;

  for_each_message(file.data(), file.size(), [&](const unsigned char* m, uint16_t len) {
    if (mismatch) return;
    ++idx;
    dispatch(m, len, ref);
    dispatch(m, len, fast);

    if (m[0] == 'S' || m[0] == 'R') return;
    uint16_t loc = msg_locate(m);

    int64_t rb = ref.best_bid(loc), fb = fast.best_bid(loc);
    int64_t ra = ref.best_ask(loc), fa = fast.best_ask(loc);
    ref.snapshot(loc, a);
    fast.snapshot(loc, b);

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
  std::printf("MATCH: optimized book agrees with naive reference on all %llu messages\n",
              (unsigned long long)idx);
  std::printf("  reference live orders %zu, optimized live orders %zu\n",
              ref.live_orders(), fast.live_orders());
  return 0;
}
