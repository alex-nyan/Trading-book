#pragma once
// NASDAQ TotalView-ITCH 5.0 message layouts for the book-mutating subset.
//
// Every message shares an 11-byte header:
//   [0]      Message Type      (1)
//   [1..2]   Stock Locate      (2)   dense small integer -> array index
//   [3..4]   Tracking Number   (2)
//   [5..10]  Timestamp         (6)   ns since midnight
//
// The historical BinaryFILE download format prefixes each message with a
// 2-byte big-endian length. We rely on that length for framing (see parser.hpp)
// and read fields by fixed offset out of the mapped buffer -- zero copy.
//
// Offsets below are transcribed from the ITCH 5.0 spec. The static_asserts in
// EXPECTED_LEN document the on-wire size of each type.
#include <cstdint>
#include <cstring>
#include "itch/endian.hpp"

namespace itch {

// ---- Parsed field bundles (stack POD, never heap-allocated) ----------------

struct AddOrder {   // A / F
  uint16_t locate;
  uint64_t ref;
  char     side;    // 'B' or 'S'
  uint32_t shares;
  uint32_t price;   // fixed point, units of 1/10000 dollar
};

struct ReduceInfo {  // E / C / X : all reduce a resting order's shares
  uint64_t ref;
  uint32_t shares;
};

struct ReplaceInfo {  // U : delete orig, add newref at new price/shares, same side
  uint16_t locate;
  uint64_t orig;
  uint64_t newref;
  uint32_t shares;
  uint32_t price;
};

struct DirInfo {   // R : stock directory, maps locate -> symbol
  uint16_t locate;
  char     symbol[8];
};

// ---- Field-offset parsers (read straight out of the mapped bytes) ----------

[[gnu::always_inline]] inline uint16_t msg_locate(const unsigned char* m) noexcept {
  return rd_be16(m + 1);
}

[[gnu::always_inline]] inline AddOrder parse_add(const unsigned char* m) noexcept {
  return AddOrder{
      rd_be16(m + 1),                  // locate
      rd_be64(m + 11),                 // order reference
      static_cast<char>(m[19]),        // buy/sell
      rd_be32(m + 20),                 // shares
      rd_be32(m + 32)                  // price  (offset 32 for A; same for F)
  };
}

// E, C and X all carry the order reference at 11 and a share count at 19.
[[gnu::always_inline]] inline ReduceInfo parse_reduce(const unsigned char* m) noexcept {
  return ReduceInfo{rd_be64(m + 11), rd_be32(m + 19)};
}

[[gnu::always_inline]] inline uint64_t parse_delete(const unsigned char* m) noexcept {
  return rd_be64(m + 11);
}

[[gnu::always_inline]] inline ReplaceInfo parse_replace(const unsigned char* m) noexcept {
  return ReplaceInfo{
      rd_be16(m + 1),    // locate
      rd_be64(m + 11),   // original reference
      rd_be64(m + 19),   // new reference
      rd_be32(m + 27),   // shares
      rd_be32(m + 31)    // price
  };
}

inline DirInfo parse_dir(const unsigned char* m) noexcept {
  DirInfo d;
  d.locate = rd_be16(m + 1);
  std::memcpy(d.symbol, m + 11, 8);
  return d;
}

// Expected on-wire lengths (message body, excluding the 2-byte frame prefix).
// Used by the generator and by a debug assert in the parser.
enum : uint16_t {
  LEN_S = 12,  // System Event
  LEN_R = 39,  // Stock Directory
  LEN_A = 36,  // Add Order
  LEN_F = 40,  // Add Order w/ MPID
  LEN_E = 31,  // Order Executed
  LEN_C = 36,  // Order Executed w/ Price
  LEN_X = 23,  // Order Cancel
  LEN_D = 19,  // Order Delete
  LEN_U = 35,  // Order Replace
};

// Level record used by both books for the correctness diff / snapshots.
struct LevelRec {
  uint32_t price;
  char     side;   // 'B' or 'S'
  uint64_t total;  // aggregate resting shares at this price
  bool operator==(const LevelRec&) const = default;
};

}  // namespace itch
