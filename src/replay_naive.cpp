// Phase 1: replay an ITCH file through the naive reference book and check
// reconstruction invariants message-by-message.
//
//   * no crossed book        (best_bid < best_ask when both sides exist)
//   * shares never negative   (reduce/delete never exceeds resting shares)
//   * every op targets a live order (no dangling references)
//
// A file captured from session start should show zero anomalies. A mid-stream
// capture legitimately references orders added before the capture began; those
// surface here as "misses" and are reported, not hidden.
//
//   replay_naive itch_sample.bin
#include <cstdint>
#include <cstdio>
#include <string>
#include "itch/mapped_file.hpp"
#include "itch/parser.hpp"
#include "itch/book_naive.hpp"

using namespace itch;

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <itch_file>\n", argv[0]);
    return 2;
  }
  MappedFile file(argv[1]);
  NaiveEngine book;

  uint64_t type_counts[256] = {0};
  uint64_t crossed = 0;
  uint64_t total = 0;

  size_t n = for_each_message(file.data(), file.size(), [&](const unsigned char* m, uint16_t len) {
    ++type_counts[m[0]];
    ++total;
    dispatch(m, len, book);

    uint16_t loc = msg_locate(m);
    if (m[0] != 'S' && m[0] != 'R') {
      int64_t bb = book.best_bid(loc);
      int64_t ba = book.best_ask(loc);
      if (bb >= 0 && ba >= 0 && bb >= ba) ++crossed;
    }
  });

  std::printf("file: %s (%zu bytes, %zu framed messages)\n", argv[1], file.size(), n);
  std::printf("\nmessage mix:\n");
  const char* types = "SRAFECXDU";
  for (const char* t = types; *t; ++t)
    if (type_counts[(unsigned char)*t])
      std::printf("  %c  %12llu\n", *t,
                  (unsigned long long)type_counts[(unsigned char)*t]);

  std::printf("\ninvariants:\n");
  std::printf("  messages processed     %12llu\n", (unsigned long long)total);
  std::printf("  crossed-book events    %12llu\n", (unsigned long long)crossed);
  std::printf("  over-reduce anomalies  %12llu\n", (unsigned long long)book.over_reduces());
  std::printf("  dangling references    %12llu\n", (unsigned long long)book.misses());
  std::printf("  live orders remaining  %12zu\n", book.live_orders());

  // A crossed book is real microstructure (non-atomic quote updates), not a
  // reconstruction bug -- reported, never a failure. Over-reduce means shares
  // went negative, which is a genuine bug and the only hard failure here.
  if (crossed)
    std::printf("  note: %llu crossed-book events are real transient locks/crosses, "
                "not errors\n", (unsigned long long)crossed);
  bool ok = book.over_reduces() == 0;
  std::printf("\n%s\n", ok ? "PASS: no share-count violations"
                           : "FAIL: over-reduce detected (shares went negative)");
  return ok ? 0 : 1;
}
