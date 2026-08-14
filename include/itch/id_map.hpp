#pragma once
// Open-addressing hash map: order reference (uint64) -> FastOrder*.
//
// Why not std::unordered_map? It node-allocates on every insert -- an
// allocation on the hot path, exactly what the design forbids. This is a flat
// linear-probing table with backward-shift deletion (Knuth 6.4 alg R): no
// tombstones, no per-op allocation once reserved. ITCH references start at 1,
// so key 0 is a safe "empty" sentinel.
#include <cstddef>
#include <cstdint>
#include <vector>
#include "itch/order_pool.hpp"

namespace itch {

class IdMap {
 public:
  explicit IdMap(size_t expected = 1u << 20) { reserve(expected); }

  void reserve(size_t expected) {
    size_t want = 16;
    // keep load factor under ~0.7
    while (want * 7 < (expected + 1) * 10) want <<= 1;
    if (want <= slots_.size()) return;
    std::vector<Slot> old = std::move(slots_);
    slots_.assign(want, Slot{});
    mask_ = want - 1;
    count_ = 0;
    for (const Slot& s : old)
      if (s.key) insert(s.key, s.val);
  }

  [[gnu::always_inline]] FastOrder* find(uint64_t key) const {
    size_t i = hash(key) & mask_;
    while (slots_[i].key) {
      if (slots_[i].key == key) return slots_[i].val;
      i = (i + 1) & mask_;
    }
    return nullptr;
  }

  void insert(uint64_t key, FastOrder* val) {
    if ((count_ + 1) * 10 >= slots_.size() * 7) reserve(count_ * 2 + 16);
    size_t i = hash(key) & mask_;
    while (slots_[i].key) {
      if (slots_[i].key == key) {  // overwrite
        slots_[i].val = val;
        return;
      }
      i = (i + 1) & mask_;
    }
    slots_[i] = Slot{key, val};
    ++count_;
  }

  void erase(uint64_t key) {
    size_t i = hash(key) & mask_;
    while (slots_[i].key) {
      if (slots_[i].key == key) break;
      i = (i + 1) & mask_;
    }
    if (!slots_[i].key) return;  // not present
    // Backward-shift: pull up any following entries that probed past slot i.
    size_t j = i;
    while (true) {
      slots_[i] = Slot{};
      size_t k;
      do {
        j = (j + 1) & mask_;
        if (!slots_[j].key) {
          --count_;
          return;
        }
        k = hash(slots_[j].key) & mask_;
        // is slot j reachable from a probe that started at or before i?
      } while ((i <= j) ? (i < k && k <= j) : (i < k || k <= j));
      slots_[i] = slots_[j];
      i = j;
    }
  }

  size_t size() const { return count_; }

 private:
  struct Slot {
    uint64_t key = 0;
    FastOrder* val = nullptr;
  };

  // splitmix64 finalizer -- good avalanche for sequential-ish reference numbers.
  static uint64_t hash(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
  }

  std::vector<Slot> slots_;
  size_t mask_ = 0;
  size_t count_ = 0;
};

}  // namespace itch
