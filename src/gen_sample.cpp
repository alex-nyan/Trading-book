// Synthetic NASDAQ TotalView-ITCH 5.0 feed generator.
//
// Emits a correctly framed, big-endian BinaryFILE stream containing only the
// book-mutating subset the handler implements (S,R,A,F,E,C,X,D,U). It keeps its
// own model of live orders so every E/C/X/D/U targets a real resting order and
// share counts stay non-negative -- a valid feed the parser and books can be
// exercised and validated against without proprietary NASDAQ data.
//
// This is a stand-in ONLY. The same tools consume a real NASDAQ/Databento ITCH
// file unchanged; drop one in and point replay_naive / diff / bench at it.
//
//   gen_sample --out itch_sample.bin --symbols 8 --messages 2000000 --seed 42
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "itch/endian.hpp"
#include "itch/messages.hpp"

using namespace itch;

namespace {

// Deterministic PRNG (xorshift64*) -- reproducible feeds from a seed.
struct Rng {
  uint64_t s;
  explicit Rng(uint64_t seed) : s(seed ? seed : 0x9e3779b97f4a7c15ull) {}
  uint64_t next() {
    s ^= s >> 12;
    s ^= s << 25;
    s ^= s >> 27;
    return s * 0x2545f4914f6cdd1dull;
  }
  uint32_t range(uint32_t n) { return static_cast<uint32_t>(next() % n); }
};

struct LiveOrder {
  uint64_t ref;
  uint16_t locate;
  char side;
  uint32_t price;
  uint32_t shares;
};

constexpr int kSpread = 50;        // ticks either side of mid
constexpr uint32_t kMidBase = 1000000;  // $100.0000 in 1/10000 units

FILE* g_out = nullptr;
uint64_t g_ts = 34200ull * 1000000000ull;  // 09:30:00 in ns

void emit(unsigned char* body, uint16_t len) {
  unsigned char frame[2];
  wr_be16(frame, len);
  std::fwrite(frame, 1, 2, g_out);
  std::fwrite(body, 1, len, g_out);
}

void hdr(unsigned char* m, char type, uint16_t locate) {
  m[0] = static_cast<unsigned char>(type);
  wr_be16(m + 1, locate);
  wr_be16(m + 3, 0);          // tracking number
  wr_be48(m + 5, g_ts);
  g_ts += 100;                // advance 100 ns per message
}

void emit_system(char code) {
  unsigned char m[LEN_S];
  hdr(m, 'S', 0);
  m[11] = static_cast<unsigned char>(code);
  emit(m, LEN_S);
}

void emit_directory(uint16_t locate, const char* sym) {
  unsigned char m[LEN_R];
  std::memset(m, 0, sizeof(m));
  hdr(m, 'R', locate);
  std::memset(m + 11, ' ', 8);
  std::memcpy(m + 11, sym, std::strlen(sym));
  m[19] = 'Q';               // market category
  m[20] = ' ';               // financial status
  wr_be32(m + 21, 100);      // round lot size
  m[25] = 'N';
  emit(m, LEN_R);
}

void emit_add(uint64_t ref, uint16_t locate, char side, uint32_t shares, uint32_t price,
              bool mpid) {
  unsigned char m[LEN_F];
  hdr(m, mpid ? 'F' : 'A', locate);
  wr_be64(m + 11, ref);
  m[19] = static_cast<unsigned char>(side);
  wr_be32(m + 20, shares);
  std::memset(m + 24, ' ', 8);  // stock (routing uses locate; symbol cosmetic)
  wr_be32(m + 32, price);
  if (mpid) {
    std::memcpy(m + 36, "MMID", 4);
    emit(m, LEN_F);
  } else {
    emit(m, LEN_A);
  }
}

void emit_executed(uint64_t ref, uint32_t shares, uint16_t locate, bool with_price,
                   uint32_t price) {
  unsigned char m[LEN_C];
  hdr(m, with_price ? 'C' : 'E', locate);
  wr_be64(m + 11, ref);
  wr_be32(m + 19, shares);
  wr_be64(m + 23, 0);        // match number
  if (with_price) {
    m[31] = 'Y';             // printable
    wr_be32(m + 32, price);
    emit(m, LEN_C);
  } else {
    emit(m, LEN_E);
  }
}

void emit_cancel(uint64_t ref, uint32_t shares, uint16_t locate) {
  unsigned char m[LEN_X];
  hdr(m, 'X', locate);
  wr_be64(m + 11, ref);
  wr_be32(m + 19, shares);
  emit(m, LEN_X);
}

void emit_delete(uint64_t ref, uint16_t locate) {
  unsigned char m[LEN_D];
  hdr(m, 'D', locate);
  wr_be64(m + 11, ref);
  emit(m, LEN_D);
}

void emit_replace(uint64_t orig, uint64_t nref, uint32_t shares, uint32_t price,
                  uint16_t locate) {
  unsigned char m[LEN_U];
  hdr(m, 'U', locate);
  wr_be64(m + 11, orig);
  wr_be64(m + 19, nref);
  wr_be32(m + 27, shares);
  wr_be32(m + 31, price);
  emit(m, LEN_U);
}

}  // namespace

int main(int argc, char** argv) {
  std::string out = "itch_sample.bin";
  int symbols = 8;
  long messages = 2000000;
  uint64_t seed = 42;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto val = [&]() { return (i + 1 < argc) ? argv[++i] : ""; };
    if (a == "--out") out = val();
    else if (a == "--symbols") symbols = std::atoi(val());
    else if (a == "--messages") messages = std::atol(val());
    else if (a == "--seed") seed = std::strtoull(val(), nullptr, 10);
    else { std::fprintf(stderr, "unknown arg %s\n", a.c_str()); return 2; }
  }
  if (symbols < 1) symbols = 1;

  g_out = std::fopen(out.c_str(), "wb");
  if (!g_out) { std::perror("fopen"); return 1; }

  Rng rng(seed);
  std::vector<uint32_t> mid(symbols);
  for (int s = 0; s < symbols; ++s) mid[s] = kMidBase + s * 500;  // distinct books

  emit_system('O');  // start of messages
  for (int s = 0; s < symbols; ++s) {
    char sym[9];
    std::snprintf(sym, sizeof(sym), "SYM%d", s);
    emit_directory(static_cast<uint16_t>(s), sym);
  }

  std::vector<LiveOrder> live;
  live.reserve(1 << 16);
  uint64_t next_ref = 1;
  long emitted = 0;

  // Warm the books up with some resting liquidity first.
  auto make_add = [&]() {
    uint16_t loc = static_cast<uint16_t>(rng.range(symbols));
    bool buy = rng.range(2) == 0;
    uint32_t px = buy ? mid[loc] - 1 - rng.range(kSpread)
                      : mid[loc] + 1 + rng.range(kSpread);
    uint32_t sh = (rng.range(20) + 1) * 100;
    bool mpid = rng.range(8) == 0;
    uint64_t ref = next_ref++;
    emit_add(ref, loc, buy ? 'B' : 'S', sh, px, mpid);
    live.push_back({ref, loc, buy ? 'B' : 'S', px, sh});
    ++emitted;
  };

  for (int i = 0; i < 2000 && emitted < messages; ++i) make_add();

  while (emitted < messages) {
    // Bias toward adds when the book is thin, toward mutations when it is deep.
    uint32_t roll = rng.range(100);
    if (live.empty() || roll < 45) {
      make_add();
      continue;
    }
    size_t idx = rng.range(static_cast<uint32_t>(live.size()));
    LiveOrder& o = live[idx];
    uint32_t action = rng.range(100);

    if (action < 30) {                       // Order Executed (E) partial/full
      uint32_t n = 1 + rng.range(o.shares);
      n = (n / 100) * 100; if (n == 0) n = 100; if (n > o.shares) n = o.shares;
      emit_executed(o.ref, n, o.locate, false, 0);
      o.shares -= n;
    } else if (action < 45) {                // Executed with Price (C)
      uint32_t n = 1 + rng.range(o.shares);
      n = (n / 100) * 100; if (n == 0) n = 100; if (n > o.shares) n = o.shares;
      emit_executed(o.ref, n, o.locate, true, o.price);
      o.shares -= n;
    } else if (action < 65) {                // Order Cancel (X) partial
      uint32_t n = 1 + rng.range(o.shares);
      n = (n / 100) * 100; if (n == 0) n = 100; if (n > o.shares) n = o.shares;
      emit_cancel(o.ref, n, o.locate);
      o.shares -= n;
    } else if (action < 82) {                // Order Delete (D)
      emit_delete(o.ref, o.locate);
      o.shares = 0;
    } else {                                 // Order Replace (U)
      uint32_t px = (o.side == 'B') ? mid[o.locate] - 1 - rng.range(kSpread)
                                    : mid[o.locate] + 1 + rng.range(kSpread);
      uint32_t sh = (rng.range(20) + 1) * 100;
      uint64_t nref = next_ref++;
      emit_replace(o.ref, nref, sh, px, o.locate);
      o = {nref, o.locate, o.side, px, sh};  // model follows the replace
    }
    ++emitted;

    if (o.shares == 0) {  // drop drained/deleted orders (swap-erase)
      live[idx] = live.back();
      live.pop_back();
    }
  }

  emit_system('C');  // end of messages
  std::fclose(g_out);
  std::printf("wrote %ld messages across %d symbols to %s\n", emitted, symbols, out.c_str());
  return 0;
}
