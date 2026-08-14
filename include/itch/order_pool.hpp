#pragma once
// Order pool with stable addresses and a free list. Never new/delete on the
// hot path: freed slots are recycled through an intrusive free list threaded
// on FastOrder::next. Storage grows in fixed blocks (rare, off the hot path);
// blocks never move, so every FastOrder* stays valid for the run.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace itch {

// Resting order. The list linkage lives inside the struct (intrusive), so
// inserting/removing from a price level touches no allocator.
struct FastOrder {
  uint64_t ref;
  uint32_t price;   // tick (absolute, 1/10000 dollar)
  uint32_t shares;
  uint16_t locate;
  char     side;    // 'B' or 'S'
  FastOrder* prev;  // intrusive within a price level's list
  FastOrder* next;  // intrusive; also reused as free-list link when pooled
};

class OrderPool {
 public:
  explicit OrderPool(size_t block = 1u << 20) : block_(block) { new_block(); }

  FastOrder* alloc() {
    if (free_) {
      FastOrder* o = free_;
      free_ = o->next;
      return o;
    }
    if (used_ == block_) new_block();
    return &blocks_.back()[used_++];
  }

  void free(FastOrder* o) {
    o->next = free_;
    free_ = o;
  }

 private:
  void new_block() {
    blocks_.push_back(std::make_unique<FastOrder[]>(block_));
    used_ = 0;
  }

  std::vector<std::unique_ptr<FastOrder[]>> blocks_;
  size_t block_;
  size_t used_ = 0;
  FastOrder* free_ = nullptr;
};

}  // namespace itch
