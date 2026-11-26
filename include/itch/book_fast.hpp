#pragma once
// Optimized order book -- the Section 5 design, hardened for real ITCH data.
//
//   * bid and ask are TWO INDEPENDENT sides (a locked/crossed market can rest
//     orders on both sides of the SAME price -- one shared level would merge them)
//   * each side keeps near-touch levels in a FLAT ARRAY indexed by tick (windowed)
//   * plus a HASH-MAP OVERFLOW for sparse far-from-touch levels
//   * resting orders in an INTRUSIVE doubly-linked list per level
//   * an ID -> order* HASH MAP for O(1) execute / cancel / delete / replace
//   * an ORDER POOL, so nothing on the hot path calls the allocator
//
// Two real-data lessons drove this shape (diagnosed on 12/30/2019):
//   1. STUB QUOTES. Market makers post $0.0001 / $199,999.99 quotes, so almost
//      every symbol spans ~2e9 ticks. A pure flat array OOMs -> the array covers
//      a bounded window near the inside market (where the churn is) and rare far
//      levels live in the overflow map.
//   2. LOCKED/CROSSED BOOKS. Non-atomic quote updates transiently put a bid and
//      an ask at the same price. A single-sided level per price merges them and
//      corrupts the book -> bid and ask are separate structures here.
#include <cstdint>
#include <vector>
#include <unordered_map>
#include <algorithm>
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
    Side& s = (a.side == 'B') ? b.bid : b.ask;
    if (!s.inited && windowable(a.price)) init_window(s, a.price);

    Level* lvp;
    if (in_window(s, a.price)) {
      lvp = &s.levels[a.price - s.base];
      if (s.occ_lo < 0 || (int64_t)a.price < s.occ_lo) s.occ_lo = a.price;
      if ((int64_t)a.price > s.occ_hi) s.occ_hi = a.price;
    } else {
      lvp = &s.far[a.price];
      ++far_adds_;
    }
    Level& lv = *lvp;

    FastOrder* o = pool_.alloc();
    o->ref = a.ref;
    o->price = a.price;
    o->shares = a.shares;
    o->locate = a.locate;
    o->side = a.side;

    o->prev = lv.tail;       // append (FIFO / time priority)
    o->next = nullptr;
    if (lv.tail) lv.tail->next = o; else lv.head = o;
    lv.tail = o;

    lv.total += a.shares;
    index_.insert(a.ref, o);

    if (a.side == 'B') {
      if (static_cast<int64_t>(a.price) > s.best) s.best = a.price;
    } else {
      if (s.best < 0 || static_cast<int64_t>(a.price) < s.best) s.best = a.price;
    }
  }

  void reduce(uint64_t ref, uint32_t n) {
    FastOrder* o = index_.find(ref);
    if (!o) { ++misses_; return; }
    Side& s = side_of(o);
    Level* lv = level_ptr(s, o->price);
    if (n > o->shares) ++over_;
    uint32_t dec = n < o->shares ? n : o->shares;
    o->shares -= dec;
    lv->total -= dec;
    if (o->shares == 0) remove_order(s, *lv, o);
  }

  void del(uint64_t ref) {
    FastOrder* o = index_.find(ref);
    if (!o) { ++misses_; return; }
    Side& s = side_of(o);
    Level* lv = level_ptr(s, o->price);
    lv->total -= o->shares;
    remove_order(s, *lv, o);
  }

  void replace(const ReplaceInfo& r) {
    FastOrder* o = index_.find(r.orig);
    if (!o) { ++misses_; return; }
    uint16_t loc = o->locate;
    char side = o->side;
    del(r.orig);
    add(AddOrder{loc, r.newref, side, r.shares, r.price});
  }

  void directory(const DirInfo&) {}
  void system(uint8_t) {}

  // ---- accessors mirroring NaiveEngine for the diff -----------------------

  int64_t best_bid(uint16_t locate) const {
    return locate < books_.size() ? books_[locate].bid.best : -1;
  }
  int64_t best_ask(uint16_t locate) const {
    return locate < books_.size() ? books_[locate].ask.best : -1;
  }

  void snapshot(uint16_t locate, std::vector<LevelRec>& out) const {
    out.clear();
    if (locate >= books_.size()) return;
    emit_side(books_[locate].bid, 'B', out);
    emit_side(books_[locate].ask, 'S', out);
    std::sort(out.begin(), out.end(), [](const LevelRec& x, const LevelRec& y) {
      return x.price != y.price ? x.price < y.price : x.side < y.side;
    });
  }

  uint64_t misses() const { return misses_; }
  uint64_t over_reduces() const { return over_; }
  uint64_t far_adds() const { return far_adds_; }
  size_t live_orders() const { return index_.size(); }

 private:
  struct Level {
    uint64_t total = 0;
    FastOrder* head = nullptr;
    FastOrder* tail = nullptr;
  };
  // One side of one symbol's book: a flat window near the touch + overflow map.
  struct Side {
    uint32_t base = 0;
    bool inited = false;
    std::vector<Level> levels;                 // window [base, base+size)
    std::unordered_map<uint32_t, Level> far;   // out-of-window levels
    int64_t best = -1;    // bid: highest tick; ask: lowest tick; -1 if empty
    int64_t occ_lo = -1;  // window occupied span (bounds snapshot scan)
    int64_t occ_hi = -1;
  };
  struct Book { Side bid, ask; };

#ifndef ITCH_KWIN
#define ITCH_KWIN (1u << 12)   // 4096 ticks ($0.4096)/side; override at compile time
#endif
  static constexpr uint32_t kWin = ITCH_KWIN;
  static constexpr uint32_t kWinLo = 100;            // $0.01
  static constexpr uint32_t kWinHiExcl = 1000000000; // $100,000

  static bool windowable(uint32_t px) { return px >= kWinLo && px < kWinHiExcl; }
  static bool in_window(const Side& s, uint32_t px) {
    return s.inited && px >= s.base && px < s.base + s.levels.size();
  }
  Side& side_of(FastOrder* o) {
    Book& b = books_[o->locate];
    return o->side == 'B' ? b.bid : b.ask;
  }

  void ensure_book(uint16_t locate) {
    if (locate >= books_.size()) books_.resize(locate + 1);
  }
  void init_window(Side& s, uint32_t price) {
    s.base = price > kWin / 2 ? price - kWin / 2 : 0;
    s.levels.assign(kWin, Level{});
    s.inited = true;
    // Orders that arrived before init went to the overflow map. Any whose price
    // now falls inside the window must move into the array, otherwise the same
    // price would live in both structures and level_ptr would see only the
    // window copy. (Happens for stub ticks when base==0.) far is tiny here.
    for (auto it = s.far.begin(); it != s.far.end();) {
      if (it->first >= s.base && it->first < s.base + kWin) {
        s.levels[it->first - s.base] = it->second;
        if (s.occ_lo < 0 || (int64_t)it->first < s.occ_lo) s.occ_lo = it->first;
        if ((int64_t)it->first > s.occ_hi) s.occ_hi = it->first;
        it = s.far.erase(it);
      } else {
        ++it;
      }
    }
  }
  static Level* level_ptr(Side& s, uint32_t px) {
    if (in_window(s, px)) return &s.levels[px - s.base];
    return &s.far.at(px);  // order exists, so its level exists
  }

  static void unlink(Level& lv, FastOrder* o) {
    if (o->prev) o->prev->next = o->next; else lv.head = o->next;
    if (o->next) o->next->prev = o->prev; else lv.tail = o->prev;
  }

  void remove_order(Side& s, Level& lv, FastOrder* o) {
    unlink(lv, o);
    if (lv.head == nullptr) {  // level drained
      bool inwin = in_window(s, o->price);
      if (static_cast<int64_t>(o->price) == s.best)
        advance_best(s, o->side == 'B');
      if (!inwin) s.far.erase(o->price);
    }
    index_.erase(o->ref);
    pool_.free(o);
  }

  // New best for a side = the extreme remaining tick across window AND overflow.
  // The window is never preferred: if it is anchored away from the true market
  // (thin symbol whose first price was far from where it trades), the real
  // levels can sit in the overflow map, so both must be considered.
  static void advance_best(Side& s, bool is_bid) {
    int64_t best = -1;
    if (s.inited) {
      int64_t lo = s.base;
      int64_t hi = static_cast<int64_t>(s.base) + static_cast<int64_t>(s.levels.size()) - 1;
      if (is_bid) {
        for (int64_t t = std::min<int64_t>(s.best, hi); t >= lo; --t)
          if (s.levels[t - s.base].total > 0) { best = t; break; }
      } else {
        for (int64_t t = std::max<int64_t>(s.best, lo); t <= hi; ++t)
          if (s.levels[t - s.base].total > 0) { best = t; break; }
      }
    }
    for (const auto& [px, lv] : s.far) {
      if (lv.total == 0) continue;
      int64_t p = px;
      if (is_bid ? (p > best) : (best < 0 || p < best)) best = p;
    }
    s.best = best;
  }

  static void emit_side(const Side& s, char side, std::vector<LevelRec>& out) {
    if (s.occ_lo >= 0)
      for (int64_t t = s.occ_lo; t <= s.occ_hi; ++t) {
        const Level& lv = s.levels[t - s.base];
        if (lv.total) out.push_back({static_cast<uint32_t>(t), side, lv.total});
      }
    for (const auto& [px, lv] : s.far)
      if (lv.total) out.push_back({px, side, lv.total});
  }

  std::vector<Book> books_;  // indexed by stock locate
  OrderPool pool_;
  IdMap index_;              // reference -> resting order
  uint64_t misses_ = 0;
  uint64_t over_ = 0;
  uint64_t far_adds_ = 0;
};

}  // namespace itch
