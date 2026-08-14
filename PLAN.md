# PLAN — ITCH Feed Handler + Order Book Reconstruction

## 0. What this project is
Build a market data feed handler that parses NASDAQ TotalView-ITCH 5.0 binary
messages and reconstructs the limit order book in real time. Replay a recorded
ITCH file off disk, rebuild the full book, and measure per-message processing
latency at the tail.

The deliverable is not a UI or a running app. It is a clean repository, a latency
histogram with p50/p99/p99.9/max, and a short writeup that explains the
methodology and the causal story behind the tail. The benchmark and the design
rationale are the demo.

## 1. Definition of done
- The parser handles every book-mutating message type with zero allocation and
  zero copy on the hot path.
- The reconstructed book is provably correct, validated by diffing against a
  naive reference implementation on the same input.
- The optimized book uses a flat array indexed by tick, intrusive linked lists
  per price level, and an order-ID hash map for O(1) cancel and modify.
- The benchmark harness produces a full latency histogram with warm-up, core
  pinning, and explicit coordinated-omission handling.
- The README explains the data structure choices and attributes the tail to
  specific causes found with perf.

## 2. Scope boundaries
In scope: file replay, parsing, book reconstruction, single-threaded hot path,
measurement.

Optional stretch (Phase 4): network replay, kernel-bypass receive with AF_XDP,
lock-free SPSC queue between a network thread and a book thread.

Out of scope: any trading strategy, alpha, backtester, or PnL. This is
infrastructure.

## 3. Tech stack
C++20, CMake + Ninja, GCC 13+/Clang 17+, Linux (for perf, pinning, AF_XDP),
timing via rdtscp cross-checked with clock_gettime(CLOCK_MONOTONIC_RAW),
HdrHistogram, Google Benchmark, GoogleTest/Catch2, ASan/UBSan/TSan, perf.

## 4. Architecture
```
file (mmap) -> parser (dispatch on msg type) -> book engine -> stats sink
                                                     |
                                             measurement taps
```

## 5. The order book data structure
- Price levels in a flat array indexed by tick.
- Resting orders in an intrusive doubly-linked list per level.
- Hash map from order reference number to the order's location for O(1)
  cancel/delete/modify.
- Pre-allocated order pool; recycle freed slots; never new/delete on the hot
  path.
- `std::map<price, level>` is the wrong answer (red-black tree pointer-chases
  through cache).

## 6. Minimal message set
S, R, A, F, E, C, X, D, U mutate the displayable book. Defer P, Q, NOII.

## 7. Phased plan
- Phase 0 — environment and spec.
- Phase 1 — parser + naive book, validated by invariants.
- Phase 2 — optimized book + measurement; diff vs naive; histogram + perf tail.
- Phase 3 — writeup and polish.
- Phase 4 — stretch: network replay, AF_XDP, lock-free SPSC.

## 8. Measurement discipline
Report the distribution, never a single average. Understand coordinated omission
(Gil Tene). Pin the measurement thread; disable frequency scaling/turbo or record
that you did not. Warm up caches and branch predictor. Know and subtract timer
overhead. Attribute the tail to a specific cause.

## 9. Data and spec
Spec: NASDAQ TotalView-ITCH 5.0. Data: NASDAQ historical samples (rotate; grab
early), Databento fallback. Cross-check layout understanding against the
stefan-jansen Python ITCH parser (not a design model).

## 10. Required reading
ITCH 5.0 spec; Gil Tene "How NOT to Measure Latency"; WK Selph "How to Build a
Fast Limit Order Book"; Drepper "What Every Programmer Should Know About Memory";
Thompson Mechanical Sympathy; Agner Fog; Brendan Gregg; Herb Sutter "atomic<>
Weapons".

## 11. Anti-signals to avoid
A single average latency number; `std::map` for the book; allocation on the hot
path; a GUI; indefensible nanosecond claims; calling a toy production grade;
leaving Phase 2 half finished.

## 12. Honest caveats
Clears the engineering bar; does not touch the probability/EV/mental-math screen.
Highest signal for Jump, Optiver, HRT, Citadel Securities, Tower; less so at Jane
Street. GPU work does not transfer cleanly; this is a CPU/cache/kernel story in
nanoseconds.

---

### Environment note (this repo)
Development happens on an Apple M3 Pro (arm64, macOS): fully portable Phases 1
and 2 (parser, both books, exact diff, throughput) run here today. The
perf-attributed **per-op tail** in nanoseconds is deferred to an x86-64 Linux box
with `rdtscp` + `perf`, because that measurement is meaningless on the Mac's
~24 MHz timebase and macOS has no `perf`/hard core-pinning. See the README
"Measurement" and "Deferred to Linux" sections.
