# NASDAQ ITCH 5.0 Feed Handler + Order Book Reconstruction

A single-threaded market-data feed handler that parses NASDAQ TotalView-ITCH 5.0
binary messages and reconstructs the full limit order book, plus a measurement
harness for per-message processing latency. Infrastructure, not a trading system:
there is no strategy, alpha, or PnL here.

The artifact is the **data-structure design**, a **provably correct
reconstruction** (diffed against a naive reference), and an **honest latency
methodology** — not a UI.

---

## Status

| Phase | Scope | State |
|------|-------|-------|
| 1 | Parser + naive reference book, validated by invariants | ✅ done |
| 2a | Optimized book, diffed message-by-message vs reference | ✅ exact match |
| 2b | Measurement harness (timer, warm-up, pinning, histogram, CO) | ✅ built; per-op tail deferred to Linux |
| 3 | Writeup / polish | ✅ this README + reproducible script |
| 4 | Network replay / AF_XDP / lock-free SPSC | ⛔ not started (stretch) |

**Why the per-op tail is "deferred to Linux."** This repo is developed on an Apple
M3 Pro (arm64, macOS). Everything except the nanosecond tail measurement is
platform-independent and runs here. The tail is not, and pretending otherwise
would be the exact measurement dishonesty this kind of project is meant to avoid:

- macOS has no `perf` — you cannot attribute a tail to cache misses / branch
  mispredicts / page faults with hardware counters.
- The Apple-Silicon userspace timebase runs at ~24 MHz (~42 ns/tick), so a book
  op of a few ns is **below timer resolution**; the per-op histogram quantizes.
- macOS has no hard core-pinning (`sched_setaffinity`) and no turbo/frequency
  control from userspace.

So on the Mac we report what is honest here — **throughput and mean ns/msg** — and
the harness is written so the nanosecond per-op tail is a **recompile** on x86-64
Linux (`rdtscp` + `perf`), not a rewrite. See [Measurement](#measurement).

---

## Quick start

```bash
./build.sh                       # builds tools + tests (Apple clang / gcc, no deps)
./build/bin/test_all             # unit tests

# generate a synthetic but valid ITCH feed (stand-in for NASDAQ/Databento data)
./build/bin/gen_sample --out itch_sample.bin --messages 1000000 --symbols 8

./build/bin/replay_naive itch_sample.bin   # Phase 1: invariants
./build/bin/diff        itch_sample.bin    # Phase 2a: optimized == reference
./build/bin/bench       itch_sample.bin    # Phase 2b: latency / throughput

# or everything at once:
scripts/reproduce.sh 1000000 8 42
```

Point any tool at a **real** NASDAQ or Databento ITCH 5.0 file instead of the
generated one — the framing and layouts are the real thing (see
[Data](#data-and-the-synthetic-generator)).

---

## Architecture

```
file ──mmap──▶ frame walker ──dispatch(msg type)──▶ book engine ──▶ stats/snapshot
                (2-byte len)     (switch → jump table)   (mutates)        │
                                                                    measurement taps
```

- **`mmap`** the file; walk it as one byte stream (`include/itch/mapped_file.hpp`).
  No line reads, no per-message buffer copies.
- **Framing** (`parser.hpp`): the BinaryFILE download format prefixes each message
  with a 2-byte big-endian length. Read length, hand the body to a callback,
  advance.
- **Parse** fields straight out of the mapped bytes at fixed offsets, byte-swapping
  big-endian integers on read (`endian.hpp`, `messages.hpp`). Zero copy.
- **Dispatch** on the one-byte message type with a `switch` so the compiler builds
  a jump table — no map of function pointers, no virtual calls.
- **Book engine** mutates state and allocates nothing on the hot path.

The same `dispatch<Book>()` template drives both the naive and the optimized book,
so they consume byte-for-byte identical inputs — which is what makes the
correctness diff meaningful.

## The order book data structure

This is the part an interviewer probes first, so it is built to the canonical
design (WK Selph, "How to Build a Fast Limit Order Book"):

| Concern | Choice | Why |
|--------|--------|-----|
| Price levels | **flat array indexed by tick**, windowed per symbol | O(1) level access, contiguous cache-friendly scans for best-price moves |
| Orders in a level | **intrusive doubly-linked list** (`prev/next` inside `FastOrder`) | insert/remove touch no allocator; preserves time priority |
| Find order by ref | **open-addressing hash map** ref → `FastOrder*` | O(1) execute / cancel / delete / replace instead of a scan |
| Order lifetime | **pooled** with a free list, stable addresses | never `new`/`delete` on the hot path; freed slots recycle |
| Symbol routing | `books_[stock_locate]` | the 2-byte Stock Locate field is designed as a dense array index |

`std::map<price, level>` is deliberately the **reference**, not the product: its
red-black tree pointer-chases through cache. It exists here only to be the oracle
the fast book is proven against.

**Zero-allocation, honestly.** The reference→order map is a hand-written
linear-probing table with backward-shift deletion (`id_map.hpp`), pre-sized so it
never rehashes at steady state — precisely because `std::unordered_map`
node-allocates on every insert, which would be an allocation on the hot path.

**Windowing (the detail the plan flags).** ITCH prices are 1/10000-dollar ticks, so
a full-range flat array per symbol is impossible. Each symbol's book allocates a
64 K-tick window (~$6.55) around the first price it sees and grows off the hot path
only if a price escapes the window (rare). Levels are addressed by tick index,
never by cached pointer, so a window grow that moves the vector stays safe.

**Best bid/ask** are tracked as absolute ticks. When the touch level drains, the
engine scans contiguous array slots toward the book for the next resting level —
a short, cache-friendly linear walk, and a genuine tail source worth measuring on
the Linux box.

## Message set

Handled (mutate the displayable book): `S` system event, `R` stock directory,
`A` add, `F` add-with-MPID, `E` executed, `C` executed-with-price, `X` cancel,
`D` delete, `U` replace. `E`/`C`/`X` all reduce a resting order's shares; `U` is a
delete + add under a new reference. `P`/`Q`/NOII are deferred by design (they do
not change the displayable book).

## Correctness

Two independent proofs, both run on every replay:

1. **Invariants** (`replay_naive`, Phase 1): no crossed book, shares never go
   negative (no over-reduce), every reduce/delete/replace targets a live order (no
   dangling reference). A capture from session start shows zero anomalies; a
   mid-stream capture legitimately references pre-capture orders, reported as
   "dangling references", not hidden.
2. **Differential test** (`diff`, Phase 2a): the optimized book and the naive
   reference are run over the same input and compared **after every message** — best
   bid, best ask, and the full sorted set of `(price, side, shares)` levels for the
   symbol that message touched. The first divergence prints with context and exits
   nonzero.

Latest run (1,000,000 messages, 8 symbols, seed 42):

```
PHASE 1  crossed=0  over_reduce=0  dangling=0            → PASS
PHASE 2a MATCH: optimized agrees with naive on all 1000010 messages
         reference live=317975, optimized live=317975
```

## Measurement

Following Gil Tene, *How NOT to Measure Latency*:

- **Distribution, never a single average** — p50/p90/p99/p99.9/p99.99/max.
- **Calibrated timer, overhead subtracted** — `rdtscp` on x86-64 (TSC hz pinned to
  `CLOCK_MONOTONIC_RAW`), `mach_absolute_time` on Apple Silicon; the cost of a
  back-to-back timer read is measured and subtracted from every sample.
- **Warm-up excluded** — the first N messages warm caches, the branch predictor and
  the book's own pages before any sample is recorded.
- **Core pinning** — `sched_setaffinity` on Linux (`--cpu N`); on macOS it is
  reported as unavailable rather than faked.
- **Coordinated omission** — service-time replay (measure each op independently)
  does not suffer CO; the `--rate` mode drives a fixed arrival rate and applies
  Tene's correction (`record_with_co`) so a stall cannot hide the latency of the
  requests queued behind it.

### Results on Apple M3 Pro (arm64) — honest for this platform

```
throughput   15.7 M msg/s   single-threaded, whole-file replay
mean         ~64 ns/msg     (includes 2 timer reads per message)
per-op p50   41.7 ns        ← one timebase tick: TIMER-QUANTIZED, not real latency
```

The per-op nanosecond percentiles are **timer-quantized** here and should not be
quoted as book-op latency. The throughput / mean numbers are real and defensible.

### Deferred to x86-64 Linux (the headline artifact)

On a bare-metal Linux box the same `bench` binary uses `rdtscp` (~ns resolution)
and produces a real per-op histogram, and `perf` attributes the tail:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
perf stat -d ./build/bin/bench itch_sample.bin --cpu 3 --warmup 200000
perf record -g ./build/bin/bench itch_sample.bin --cpu 3 && perf report
```

Expected tail causes to confirm and write up: cold price-level pages on first
touch, best-price advance scans over empty levels, id-map probe-length spikes near
resize, and TLB/cache misses on the pool. That causal story — "p99.9 is X ns and it
comes from *this*" — is the point.

## Data and the synthetic generator

Real spec: NASDAQ TotalView-ITCH 5.0. Real data: NASDAQ historical samples (they
rotate — grab one early) or Databento as a fallback. Because that data can't be
committed and rotates, `gen_sample` emits a **correctly framed, big-endian ITCH 5.0
stream** of the handled message types, keeping its own model of live orders so
every `E/C/X/D/U` targets a real resting order and shares stay non-negative. It is
a stand-in for wiring up and validating the pipeline **only** — the same tools
consume a real file unchanged. The generator writes bytes; the parser reads them
independently, so the diff is a real test, not a tautology.

## Layout

```
include/itch/   endian, messages, parser, mapped_file, order_pool, id_map,
                book_naive, book_fast, timer, hist         (header-only engine)
src/            gen_sample, replay_naive, diff, bench       (the four tools)
tests/          test_all.cpp                                (2036 checks)
build.sh        zero-dependency macOS/Linux build
CMakeLists.txt  Linux build (+ optional hdr_histogram_c / Catch2 / Google Benchmark)
scripts/        reproduce.sh
```

## Build notes / caveats

- `./build.sh` needs only a C++20 compiler. Release is `-O3 -march=native`
  (x86-64) / `-mcpu=native` (arm64).
- **Sanitizers:** the code builds clean under `-fsanitize=address,undefined`, but
  Apple clang's ASan **runtime** hangs at process start on current macOS
  (Darwin 25.x) — reproducible with a bare "hello world", so it is not this code.
  Tests build without sanitizers by default here; `SANITIZE=1 ./build.sh` produces
  the ASan+UBSan variant, which runs normally on Linux.
- This project clears an engineering bar (parsing, cache-aware data structures,
  measurement discipline). It does not claim to be "production grade," and it is
  one leg of the stool — it does not touch the probability/EV screen these firms
  also gate on.
