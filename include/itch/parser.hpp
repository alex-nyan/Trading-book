#pragma once
// Framing walker + message dispatch.
//
// BinaryFILE framing: [2-byte BE length][message body] repeated. We read the
// length, hand the body to a callback, and advance. Dispatch is a switch on the
// one-byte message type so the compiler builds a jump table -- no map of
// function pointers, no virtual calls.
#include <cstddef>
#include <cstdint>
#include "itch/endian.hpp"
#include "itch/messages.hpp"

namespace itch {

// Iterate framed messages. F is invoked as f(const unsigned char* body, uint16_t len).
// Returns the number of framed messages seen. Stops cleanly on a truncated tail.
template <class F>
inline size_t for_each_message(const unsigned char* data, size_t size, F&& f) {
  size_t off = 0;
  size_t count = 0;
  while (off + 2 <= size) {
    uint16_t len = rd_be16(data + off);
    off += 2;
    if (len == 0) continue;          // padding frame
    if (off + len > size) break;     // truncated final message
    f(data + off, len);
    off += len;
    ++count;
  }
  return count;
}

// Decode one framed body and drive the semantic callbacks on a book engine.
// Book must expose: add(AddOrder), reduce(uint64_t,uint32_t), del(uint64_t),
//                   replace(ReplaceInfo), directory(DirInfo), system(uint8_t).
// Messages that do not mutate the displayable book (P, Q, I, ...) fall through.
template <class Book>
[[gnu::always_inline]] inline void dispatch(const unsigned char* m, uint16_t /*len*/, Book& b) {
  switch (m[0]) {
    case 'A':
    case 'F':
      b.add(parse_add(m));
      break;
    case 'E':  // Order Executed
    case 'C':  // Order Executed with Price (book effect is the share reduction)
    case 'X':  // Order Cancel
    {
      ReduceInfo r = parse_reduce(m);
      b.reduce(r.ref, r.shares);
      break;
    }
    case 'D':
      b.del(parse_delete(m));
      break;
    case 'U':
      b.replace(parse_replace(m));
      break;
    case 'R':
      b.directory(parse_dir(m));
      break;
    case 'S':
      b.system(m[11]);
      break;
    default:
      break;  // non-book-mutating; deferred by design
  }
}

}  // namespace itch
