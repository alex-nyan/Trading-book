// Unit tests. Deliberately dependency-free so they compile and run under
// ASan/UBSan on this machine today; the CMake build can swap in Catch2/GoogleTest
// via FetchContent on the Linux box. Covers: endian round-trips, per-message
// parsing, the id-map (incl. backward-shift erase), order-pool recycling, and
// naive-vs-fast book equivalence on a hand-built scenario.
#include <cstdio>
#include <cstring>
#include <vector>
#include "itch/endian.hpp"
#include "itch/messages.hpp"
#include "itch/id_map.hpp"
#include "itch/order_pool.hpp"
#include "itch/book_naive.hpp"
#include "itch/book_fast.hpp"

using namespace itch;

static int g_fail = 0;
static int g_checks = 0;
#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);       \
      ++g_fail;                                                           \
    }                                                                     \
  } while (0)

static void test_endian() {
  unsigned char buf[8];
  wr_be16(buf, 0x1234);
  CHECK(rd_be16(buf) == 0x1234);
  wr_be32(buf, 0x89abcdefu);
  CHECK(rd_be32(buf) == 0x89abcdefu);
  wr_be64(buf, 0x0123456789abcdefull);
  CHECK(rd_be64(buf) == 0x0123456789abcdefull);
  wr_be48(buf, 0xa1b2c3d4e5f6ull);
  CHECK(rd_be48(buf) == 0xa1b2c3d4e5f6ull);
  // big-endian on the wire: most significant byte first
  wr_be32(buf, 0x01020304u);
  CHECK(buf[0] == 0x01 && buf[1] == 0x02 && buf[2] == 0x03 && buf[3] == 0x04);
}

static void test_parse() {
  unsigned char m[64] = {0};
  // Add Order 'A'
  m[0] = 'A';
  wr_be16(m + 1, 7);           // locate
  wr_be64(m + 11, 4242);       // ref
  m[19] = 'B';
  wr_be32(m + 20, 500);        // shares
  wr_be32(m + 32, 1001234);    // price
  AddOrder a = parse_add(m);
  CHECK(a.locate == 7 && a.ref == 4242 && a.side == 'B' && a.shares == 500 &&
        a.price == 1001234);

  // Replace 'U'
  std::memset(m, 0, sizeof(m));
  m[0] = 'U';
  wr_be16(m + 1, 3);
  wr_be64(m + 11, 100);        // orig
  wr_be64(m + 19, 200);        // new
  wr_be32(m + 27, 800);        // shares
  wr_be32(m + 31, 999999);     // price
  ReplaceInfo r = parse_replace(m);
  CHECK(r.locate == 3 && r.orig == 100 && r.newref == 200 && r.shares == 800 &&
        r.price == 999999);

  // Reduce family 'E'/'C'/'X' share offset
  std::memset(m, 0, sizeof(m));
  m[0] = 'X';
  wr_be64(m + 11, 55);
  wr_be32(m + 19, 300);
  ReduceInfo red = parse_reduce(m);
  CHECK(red.ref == 55 && red.shares == 300);
}

static void test_id_map() {
  IdMap map(8);
  OrderPool pool(16);
  std::vector<FastOrder*> os;
  for (uint64_t k = 1; k <= 1000; ++k) {
    FastOrder* o = pool.alloc();
    o->ref = k;
    map.insert(k, o);
    os.push_back(o);
  }
  CHECK(map.size() == 1000);
  for (uint64_t k = 1; k <= 1000; ++k) CHECK(map.find(k) == os[k - 1]);
  // erase evens; odds must remain findable, evens gone (exercises backshift)
  for (uint64_t k = 2; k <= 1000; k += 2) map.erase(k);
  CHECK(map.size() == 500);
  for (uint64_t k = 1; k <= 1000; ++k) {
    if (k % 2 == 0) CHECK(map.find(k) == nullptr);
    else CHECK(map.find(k) == os[k - 1]);
  }
  CHECK(map.find(123456) == nullptr);
}

static void test_pool_recycle() {
  OrderPool pool(4);
  FastOrder* a = pool.alloc();
  FastOrder* b = pool.alloc();
  pool.free(a);
  FastOrder* c = pool.alloc();  // should hand back a's slot
  CHECK(c == a);
  CHECK(b != c);
}

// Apply the same op to both engines and assert identical observable state.
struct Mirror {
  NaiveEngine ref;
  FastEngine fast;
  std::vector<LevelRec> x, y;
  void check(uint16_t loc) {
    ref.snapshot(loc, x);
    fast.snapshot(loc, y);
    CHECK(ref.best_bid(loc) == fast.best_bid(loc));
    CHECK(ref.best_ask(loc) == fast.best_ask(loc));
    CHECK(x == y);
  }
};

static void test_book_equiv() {
  Mirror m;
  auto add = [&](uint64_t ref, char s, uint32_t px, uint32_t sh) {
    AddOrder a{0, ref, s, sh, px};
    m.ref.add(a);
    m.fast.add(a);
  };
  add(1, 'B', 100, 500);
  add(2, 'B', 100, 300);
  add(3, 'S', 101, 200);
  add(4, 'S', 102, 100);
  m.check(0);
  CHECK(m.fast.best_bid(0) == 100 && m.fast.best_ask(0) == 101);

  m.ref.reduce(1, 200); m.fast.reduce(1, 200);  // level 100 -> 600
  m.check(0);

  m.ref.del(2); m.fast.del(2);                  // level 100 -> 300 (only ref1)
  m.check(0);

  m.ref.reduce(1, 300); m.fast.reduce(1, 300);  // level 100 empties -> no bids
  m.check(0);
  CHECK(m.fast.best_bid(0) == -1);

  // replace ref3 (px101) with ref5 at px103 -> best_ask stays 102 (ref4)
  m.ref.replace(ReplaceInfo{0, 3, 5, 200, 103});
  m.fast.replace(ReplaceInfo{0, 3, 5, 200, 103});
  m.check(0);
  CHECK(m.fast.best_ask(0) == 102);

  m.ref.del(4); m.fast.del(4);                  // best_ask advances 102 -> 103
  m.check(0);
  CHECK(m.fast.best_ask(0) == 103);

  // over-reduce and dangling-ref are counted, not crashed
  m.ref.reduce(999, 100); m.fast.reduce(999, 100);
  CHECK(m.ref.misses() == m.fast.misses());
}

#define RUN(f) do { std::fprintf(stderr, "[run] " #f "\n"); std::fflush(stderr); f(); } while (0)
int main() {
  RUN(test_endian);
  RUN(test_parse);
  RUN(test_id_map);
  RUN(test_pool_recycle);
  RUN(test_book_equiv);
  std::printf("%s: %d checks, %d failures\n", g_fail ? "TESTS FAILED" : "ALL TESTS PASSED",
              g_checks, g_fail);
  return g_fail ? 1 : 0;
}
