#pragma once
// Naive reference book. Correctness first, speed never. This is the oracle the
// optimized book is diffed against.
//
// std::map<price, shares> per side (deliberately the "wrong" structure the plan
// warns about) + a std::unordered_map from order reference to its location.
// A red-black tree pointer-chases through cache -- exactly why it is the
// reference and not the product.
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>
#include <algorithm>
#include "itch/messages.hpp"

namespace itch {

class NaiveEngine {
 public:
  void add(const AddOrder& a) {
    ensure(a.locate);
    orders_[a.ref] = Order{a.locate, a.side, a.price, a.shares};
    Book& bk = books_[a.locate];
    (a.side == 'B' ? bk.bids : bk.asks)[a.price] += a.shares;
  }

  // E / C / X : reduce a resting order by n shares, remove it if it hits zero.
  void reduce(uint64_t ref, uint32_t n) {
    auto it = orders_.find(ref);
    if (it == orders_.end()) {
      ++misses_;
      return;
    }
    Order& o = it->second;
    if (n > o.shares) ++over_;
    uint32_t dec = std::min(n, o.shares);
    o.shares -= dec;
    reduce_level(o, dec);
    if (o.shares == 0) orders_.erase(it);
  }

  // D : remove the order entirely.
  void del(uint64_t ref) {
    auto it = orders_.find(ref);
    if (it == orders_.end()) {
      ++misses_;
      return;
    }
    reduce_level(it->second, it->second.shares);
    orders_.erase(it);
  }

  // U : delete orig, re-add under newref with same side, new price/shares.
  void replace(const ReplaceInfo& r) {
    auto it = orders_.find(r.orig);
    if (it == orders_.end()) {
      ++misses_;
      return;
    }
    uint16_t loc = it->second.locate;
    char side = it->second.side;
    del(r.orig);
    add(AddOrder{loc, r.newref, side, r.shares, r.price});
  }

  void directory(const DirInfo&) {}
  void system(uint8_t) {}

  // ---- accessors for invariant checks and the correctness diff -------------

  int64_t best_bid(uint16_t locate) const {
    if (locate >= books_.size() || books_[locate].bids.empty()) return -1;
    return static_cast<int64_t>(books_[locate].bids.rbegin()->first);
  }
  int64_t best_ask(uint16_t locate) const {
    if (locate >= books_.size() || books_[locate].asks.empty()) return -1;
    return static_cast<int64_t>(books_[locate].asks.begin()->first);
  }

  // Sorted (price, side, total) records for a symbol. Ascending by price.
  void snapshot(uint16_t locate, std::vector<LevelRec>& out) const {
    out.clear();
    if (locate >= books_.size()) return;
    const Book& bk = books_[locate];
    for (const auto& [px, sh] : bk.bids)
      if (sh) out.push_back({px, 'B', sh});
    for (const auto& [px, sh] : bk.asks)
      if (sh) out.push_back({px, 'S', sh});
    // (price, side): a locked market can list the same price on both sides, so
    // the tiebreak must be deterministic to match the optimized book's order.
    std::sort(out.begin(), out.end(), [](const LevelRec& x, const LevelRec& y) {
      return x.price != y.price ? x.price < y.price : x.side < y.side;
    });
  }

  uint64_t misses() const { return misses_; }
  uint64_t over_reduces() const { return over_; }
  size_t live_orders() const { return orders_.size(); }

 private:
  struct Order {
    uint16_t locate;
    char side;
    uint32_t price;
    uint32_t shares;
  };
  struct Book {
    std::map<uint32_t, uint64_t> bids;  // best bid = rbegin()
    std::map<uint32_t, uint64_t> asks;  // best ask = begin()
  };

  void ensure(uint16_t locate) {
    if (locate >= books_.size()) books_.resize(locate + 1);
  }

  void reduce_level(const Order& o, uint32_t dec) {
    Book& bk = books_[o.locate];
    auto& side = (o.side == 'B') ? bk.bids : bk.asks;
    auto lv = side.find(o.price);
    if (lv == side.end()) return;
    if (dec >= lv->second)
      side.erase(lv);
    else
      lv->second -= dec;
  }

  std::vector<Book> books_;                       // indexed by stock locate
  std::unordered_map<uint64_t, Order> orders_;    // reference -> resting order
  uint64_t misses_ = 0;                           // ops targeting an unknown ref
  uint64_t over_ = 0;                             // reduce/delete exceeding shares
};

}  // namespace itch
