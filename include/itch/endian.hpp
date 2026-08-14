#pragma once
// ITCH 5.0 integers are big-endian. These helpers read/write fixed-width
// big-endian fields out of a raw byte buffer. Reads memcpy a scalar and
// byte-swap when the host is little-endian (x86 and Apple Silicon both are),
// which the compiler lowers to a single load + bswap/rev instruction.
#include <cstdint>
#include <cstring>
#include <bit>

namespace itch {

[[gnu::always_inline]] inline uint16_t rd_be16(const unsigned char* p) noexcept {
  uint16_t v;
  std::memcpy(&v, p, sizeof(v));
  if constexpr (std::endian::native == std::endian::little) return __builtin_bswap16(v);
  return v;
}

[[gnu::always_inline]] inline uint32_t rd_be32(const unsigned char* p) noexcept {
  uint32_t v;
  std::memcpy(&v, p, sizeof(v));
  if constexpr (std::endian::native == std::endian::little) return __builtin_bswap32(v);
  return v;
}

[[gnu::always_inline]] inline uint64_t rd_be64(const unsigned char* p) noexcept {
  uint64_t v;
  std::memcpy(&v, p, sizeof(v));
  if constexpr (std::endian::native == std::endian::little) return __builtin_bswap64(v);
  return v;
}

// ITCH timestamps are 6-byte big-endian nanoseconds-since-midnight.
[[gnu::always_inline]] inline uint64_t rd_be48(const unsigned char* p) noexcept {
  return (uint64_t(p[0]) << 40) | (uint64_t(p[1]) << 32) | (uint64_t(p[2]) << 24) |
         (uint64_t(p[3]) << 16) | (uint64_t(p[4]) << 8) | uint64_t(p[5]);
}

// Write helpers (used by the synthetic feed generator, never on the hot path).
inline void wr_be16(unsigned char* p, uint16_t v) noexcept {
  p[0] = uint8_t(v >> 8);
  p[1] = uint8_t(v);
}
inline void wr_be32(unsigned char* p, uint32_t v) noexcept {
  p[0] = uint8_t(v >> 24);
  p[1] = uint8_t(v >> 16);
  p[2] = uint8_t(v >> 8);
  p[3] = uint8_t(v);
}
inline void wr_be48(unsigned char* p, uint64_t v) noexcept {
  p[0] = uint8_t(v >> 40);
  p[1] = uint8_t(v >> 32);
  p[2] = uint8_t(v >> 24);
  p[3] = uint8_t(v >> 16);
  p[4] = uint8_t(v >> 8);
  p[5] = uint8_t(v);
}
inline void wr_be64(unsigned char* p, uint64_t v) noexcept {
  p[0] = uint8_t(v >> 56);
  p[1] = uint8_t(v >> 48);
  p[2] = uint8_t(v >> 40);
  p[3] = uint8_t(v >> 32);
  p[4] = uint8_t(v >> 24);
  p[5] = uint8_t(v >> 16);
  p[6] = uint8_t(v >> 8);
  p[7] = uint8_t(v);
}

}  // namespace itch
