// One-off diagnostic: price-range distribution per symbol in an ITCH file.
// Used to size/bound the optimized book's flat window against real data.
#include <cstdint>
#include <cstdio>
#include <vector>
#include <algorithm>
#include "itch/mapped_file.hpp"
#include "itch/parser.hpp"

using namespace itch;

int main(int argc, char** argv) {
  if (argc < 2) { std::fprintf(stderr, "usage: %s <itch_file>\n", argv[0]); return 2; }
  MappedFile file(argv[1]);
  std::vector<uint32_t> lo(1 << 16, 0xffffffffu), hi(1 << 16, 0);
  std::vector<uint64_t> msgcount(1 << 16, 0);
  uint64_t adds = 0, zero_px = 0;
  uint32_t gmin = 0xffffffffu, gmax = 0;

  for_each_message(file.data(), file.size(), [&](const unsigned char* m, uint16_t) {
    uint32_t px = 0; uint16_t loc = msg_locate(m);
    if (m[0] != 'S' && m[0] != 'R') ++msgcount[loc];
    if (m[0] == 'A' || m[0] == 'F') px = parse_add(m).price;
    else if (m[0] == 'U') px = parse_replace(m).price;
    else return;
    ++adds;
    if (px == 0) { ++zero_px; return; }
    if (px < lo[loc]) lo[loc] = px;
    if (px > hi[loc]) hi[loc] = px;
    if (px < gmin) gmin = px;
    if (px > gmax) gmax = px;
  });

  std::printf("adds/replaces=%llu  zero-price=%llu\n", (unsigned long long)adds,
              (unsigned long long)zero_px);
  std::printf("global price ticks: min=%u ($%.4f)  max=%u ($%.4f)\n",
              gmin, gmin / 10000.0, gmax, gmax / 10000.0);

  std::vector<std::pair<uint32_t, uint32_t>> spans;  // (span, locate)
  for (uint32_t l = 0; l < lo.size(); ++l)
    if (hi[l] >= lo[l] && lo[l] != 0xffffffffu)
      spans.push_back({hi[l] - lo[l], l});
  std::sort(spans.rbegin(), spans.rend());

  std::printf("symbols with orders: %zu\n", spans.size());
  std::printf("top-15 tick spans (span = a flat array would need this many slots):\n");
  for (size_t i = 0; i < spans.size() && i < 15; ++i)
    std::printf("  locate=%u  span=%u ticks ($%.2f)  [$%.4f .. $%.4f]\n",
                spans[i].second, spans[i].first, spans[i].first / 10000.0,
                lo[spans[i].second] / 10000.0, hi[spans[i].second] / 10000.0);

  size_t over17 = 0, over20 = 0;
  for (auto& s : spans) { if (s.first >= (1u<<17)) ++over17; if (s.first >= (1u<<20)) ++over20; }
  std::printf("symbols spanning >=131072 ticks ($13.1): %zu\n", over17);
  std::printf("symbols spanning >=1048576 ticks ($104.9): %zu\n", over20);

  std::vector<std::pair<uint64_t, uint32_t>> busy;  // (msg count, locate)
  for (uint32_t l = 0; l < msgcount.size(); ++l)
    if (msgcount[l]) busy.push_back({msgcount[l], l});
  std::sort(busy.rbegin(), busy.rend());
  std::printf("top-5 busiest symbols (locate : book-mutating messages):\n");
  for (size_t i = 0; i < busy.size() && i < 5; ++i)
    std::printf("  locate=%u  %llu msgs  [$%.4f .. $%.4f]\n", busy[i].second,
                (unsigned long long)busy[i].first, lo[busy[i].second] / 10000.0,
                hi[busy[i].second] / 10000.0);
  return 0;
}
