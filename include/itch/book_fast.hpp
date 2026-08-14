#pragma once
// Optimized order book -- the Section 5 design.
//
//   * price levels in a FLAT ARRAY indexed by tick (windowed per symbol)
//   * resting orders in an INTRUSIVE doubly-linked list per level
//   * an ID -> order* HASH MAP for O(1) execute / cancel / delete / replace
//   * an ORDER POOL, so nothing on the hot path calls the allocator
//
// Best bid/ask are tracked as absolute ticks. When the touch level empties we
// scan contiguous array slots toward the book -- cache-friendly linear walks,
// and a genuine tail source worth measuring (see the writeup).
//
// Windowing: ITCH prices are 1/10000-dollar ticks, so a full-range flat array
// per symbol is impossible. Each book allocates a window around the first price
// it sees and grows off the hot path only if price escapes the window (rare).
// Levels are addressed by tick index, never by cached pointer, so a window
// grow (which may move the vector) is safe.
#include <cstdint>
#include <vector>
#include "itch/messages.hpp"
#include "itch/order_pool.hpp"
#include "itch/id_map.hpp"

namespace itch {

class FastEngine {
 public:
  explicit FastEngine(size_t expected_orders = 1u << 20)
      : pool_(1u << 20), index_(expected_orders) {}

  void add(const AddOrder& a) {
    ensure_book(a.locate);
    Book& b = books_[a.locate];
    size_t i = ensure_index(b, a.price);
    Level& lv = b.levels[i];

    FastOrder* o = pool_.alloc();
    o->ref = a.ref;
    o->price = a.price;
    o->shares = a.shares;
    o->locate = a.locate;
    o->side = a.side;

    // append to the tail of the level's intrusive list (FIFO / time priority)
    o->prev = lv.tail;
    o->next = nullptr;
    if (lv.tail) lv.tail->next = o; else lv.head = o;
    lv.tail = o;

    lv.total += a.shares;
    lv.side = a.side;
    if (b.occ_lo < 0 || static_cast<int64_t>(a.price) < b.occ_lo) b.occ_lo = a.price;
    if (static_cast<int64_t>(a.price) > b.occ_hi) b.occ_hi = a.price;
    index_.insert(a.ref, o);

    if (a.side == 'B') {
      if (static_cast<int64_t>(a.price) > b.best_bid) b.best_bid = a.price;
    } else {
      if (b.best_ask < 0 || static_cast<int64_t>(a.price) < b.best_ask) b.best_ask = a.price;
    }
  }

  void reduce(uint64_t ref, uint32_t n) {
    FastOrder* o = index_.find(ref);
    if (!o) {
      ++misses_;
      return;
    }
    Book& b = books_[o->locate];
    Level& lv = b.levels[o->price - b.base];
    if (n > o->shares) ++over_;
    uint32_t dec = n < o->shares ? n : o->shares;
    o->shares -= dec;
    lv.total -= dec;
    if (o->shares == 0) remove_order(b, lv, o);
  }

  void del(uint64_t ref) {
    FastOrder* o = index_.find(ref);
    if (!o) {
      ++misses_;
      return;
    }
    Book& b = books_[o->locate];
    Level& lv = b.levels[o->price - b.base];
    lv.total -= o->shares;
    remove_order(b, lv, o);
  }

  void replace(const ReplaceInfo& r) {
    FastOrder* o = index_.find(r.orig);
    if (!o) {
      ++misses_;
      return;
    }
    uint16_t loc = o->locate;
    char side = o->side;
    del(r.orig);
    add(AddOrder{loc, r.newref, side, r.shares, r.price});
  }

  void directory(const DirInfo&) {}
  void system(uint8_t) {}

  // ---- accessors mirroring NaiveEngine for the diff -----------------------

  int64_t best_bid(uint16_t locate) const {
    return locate < books_.size() ? books_[locate].best_bid : -1;
  }
  int64_t best_ask(uint16_t locate) const {
    return locate < books_.size() ? books_[locate].best_ask : -1;
  }

  void snapshot(uint16_t locate, std::vector<LevelRec>& out) const {
    out.clear();
    if (locate >= books_.size()) return;
    const Book& b = books_[locate];
    if (b.occ_lo < 0) return;
    // Scan only the occupied tick span, not the whole window.
    for (int64_t t = b.occ_lo; t <= b.occ_hi; ++t) {
      const Level& lv = b.levels[t - b.base];
      if (lv.total)
        out.push_back({static_cast<uint32_t>(t), lv.side, lv.total});
    }
  }

  uint64_t misses() const { return misses_; }
  uint64_t over_reduces() const { return over_; }
  size_t live_orders() const { return index_.size(); }

 private:
  struct Level {
    uint64_t total = 0;
    FastOrder* head = nullptr;
    FastOrder* tail = nullptr;
    char side = 0;  // 'B' / 'S' while non-empty, 0 when empty
  };
  struct Book {
    uint32_t base = 0;      // tick of levels[0]
    bool inited = false;
    std::vector<Level> levels;
    int64_t best_bid = -1;  // absolute tick, -1 when no bids
    int64_t best_ask = -1;  // absolute tick, -1 when no asks
    int64_t occ_lo = -1;    // lowest tick ever occupied (bounds snapshot scan)
    int64_t occ_hi = -1;    // highest tick ever occupied
  };

  static constexpr uint32_t kWindow = 1u << 16;  // 65536 ticks ~= $6.55 window

  void ensure_book(uint16_t locate) {
    if (locate >= books_.size()) books_.resize(locate + 1);
  }

  // Return the level index for `price`, growing/rebasing the window if needed.
  // Growth is off the hot path (only on a price escaping the current window).
  size_t ensure_index(Book& b, uint32_t price) {
    if (!b.inited) {
      b.base = price > kWindow / 2 ? price - kWindow / 2 : 0;
      b.levels.assign(kWindow, Level{});
      b.inited = true;
    }
    if (price < b.base) {
      uint32_t extra = (b.base - price) + kWindow / 2;
      std::vector<Level> nl(b.levels.size() + extra);
      std::move(b.levels.begin(), b.levels.end(), nl.begin() + extra);
      b.levels = std::move(nl);
      b.base -= extra;
    }
    size_t idx = price - b.base;
    if (idx >= b.levels.size()) b.levels.resize(idx + 1 + kWindow / 2);
    return idx;
  }

  static void unlink(Level& lv, FastOrder* o) {
    if (o->prev) o->prev->next = o->next; else lv.head = o->next;
    if (o->next) o->next->prev = o->prev; else lv.tail = o->prev;
  }

  void remove_order(Book& b, Level& lv, FastOrder* o) {
    unlink(lv, o);
    if (lv.head == nullptr) {  // level fully drained
      char side = lv.side;
      lv.side = 0;
      int64_t tick = static_cast<int64_t>(o->price);
      if (side == 'B' && tick == b.best_bid)
        advance_best_bid(b);
      else if (side == 'S' && tick == b.best_ask)
        advance_best_ask(b);
    }
    index_.erase(o->ref);
    pool_.free(o);
  }

  static void advance_best_bid(Book& b) {
    int64_t t = b.best_bid;
    while (t >= static_cast<int64_t>(b.base)) {
      const Level& lv = b.levels[t - b.base];
      if (lv.total > 0 && lv.side == 'B') {
        b.best_bid = t;
        return;
      }
      --t;
    }
    b.best_bid = -1;
  }

  static void advance_best_ask(Book& b) {
    int64_t top = static_cast<int64_t>(b.base) + static_cast<int64_t>(b.levels.size()) - 1;
    int64_t t = b.best_ask;
    while (t <= top) {
      const Level& lv = b.levels[t - b.base];
      if (lv.total > 0 && lv.side == 'S') {
        b.best_ask = t;
        return;
      }
      ++t;
    }
    b.best_ask = -1;
  }

  std::vector<Book> books_;  // indexed by stock locate
  OrderPool pool_;
  IdMap index_;              // reference -> resting order
  uint64_t misses_ = 0;
  uint64_t over_ = 0;
};

}  // namespace itch
