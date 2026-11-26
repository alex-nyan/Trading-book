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
| 1 | Parser + naive reference book, validated by invariants | ✅ done, on real NASDAQ data |
| 2a | Optimized book, diffed message-by-message vs reference | ✅ exact match on 18.5 M real messages |
| 2b | Measurement harness (timer, warm-up, pinning, histogram, CO) | ✅ built; per-op tail deferred to Linux |
| 3 | Writeup / polish | ✅ this README + reproducible script |
| 4 | Network replay / AF_XDP / lock-free SPSC | ⛔ not started (stretch) |

Validated against a real **NASDAQ TotalView-ITCH 5.0** file (12/30/2019, first
572 MB / **18.5 M messages**, 8,891 symbols). See
[Real-data validation](#real-data-validation) — the real feed broke the textbook
flat-array design in four instructive ways, all now fixed and re-proven exact.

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
| Price levels near touch | **flat array indexed by tick**, bounded window per side | O(1) level access, contiguous cache-friendly scans |
| Far price levels | **hash-map overflow** per side (stubs, deep limits, drift) | keeps memory bounded when a symbol spans ~2e9 ticks |
| Bid vs ask | **two independent sides** | a locked/crossed market can rest orders at the same price on both sides |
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
node-allocates on every insert, which would be an allocation on the hot path. (The
per-symbol far-level overflow *is* a `std::unordered_map`; it is off the near-touch
hot path by construction — it holds stubs and deep levels, not the churn.)

**Windowing.** The flat array is a fixed window (default 4096 ticks = $0.41/side)
anchored on the first plausible-equity price the side sees; prices outside go to
the overflow map. Levels are addressed by tick index, never by cached pointer.
Why the design is a *hybrid* and not a pure flat array — and why the window is
small — is the whole story of [Real-data validation](#real-data-validation).

**Best bid/ask** are absolute ticks. When the touch level drains, the engine scans
contiguous array slots toward the book for the next level, then reconciles against
the overflow map. That scan over cent-sparse slots is the dominant per-message cost
and the tail source to attribute with perf on Linux.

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

Synthetic run (1,000,000 messages, 8 symbols, seed 42):

```
PHASE 1  crossed=0  over_reduce=0  dangling=0            → PASS
PHASE 2a MATCH: optimized agrees with naive on all 1000010 messages
         reference live=317975, optimized live=317975
```

Real NASDAQ run (18,487,862 messages, 8,891 symbols):

```
PHASE 1  over_reduce=0  dangling=0  crossed=413 (0.002%, real microstructure)
PHASE 2a MATCH: optimized agrees with naive on all 18487862 messages, stride-1
         reference live=1,700,215, optimized live=1,700,215
```

## Real-data validation

The synthetic feed (tight, non-overlapping price bands) passes trivially. A real
NASDAQ file does not — and finding out *why*, by diffing against the reference, is
the most valuable part of this project. Four bugs the textbook design hides, each
surfaced by the message-by-message diff and re-proven exact after the fix:

1. **Flat array is impossible over the full price range.** Market makers post
   **stub quotes** at $0.0001 and $199,999.99 to hold a two-sided quote; 6,739 of
   8,891 symbols quote both extremes, so nearly every symbol spans ~2 billion
   ticks. A pure flat array needs 2e9 slots/symbol and OOMs (first attempt hit
   3.7 GB then crashed). → **windowed flat array near the touch + a hash-map
   overflow** for the sparse far levels.
2. **`advance_best` must consult the overflow, not just the window.** A thin
   symbol whose window anchored away from where it actually trades keeps its real
   bids in the overflow map *above* the window; preferring the window returned a
   stale best. → take the true max/min across window **and** overflow.
3. **Locked/crossed books put a bid and an ask at the *same price*.** Non-atomic
   quote updates transiently cross the book (413 times here). A single-sided level
   per price merged the bid and ask into one total. → **bid and ask are two
   independent sides**, each its own window + overflow.
4. **A stub tick flips between window and overflow across init.** Sub-dollar
   symbols anchor the window at base 0, so tick 1 is *in-window* — but a stub added
   *before* init went to the overflow, leaving the same price in both structures.
   → **migrate** overflow levels into the window when it initializes.

Two further findings shaped the design and the numbers, without being bugs:

- **Cent-granularity sparsity.** ITCH ticks are $0.0001 but stocks quote in cents
  ($0.01 = 100 ticks), so a tick-indexed array is ~99% empty and `advance_best`
  scans ~100 empty ticks per price step. This — not the hash map — is the dominant
  per-message cost, and it grows with window size (see the sweep below).
- **The full universe is memory-bound.** A dense per-symbol array for all 8,891
  symbols cannot use a wide window on an 18 GB box, which is exactly why real
  systems flat-array only the handful of names they trade and keep the long tail
  in a compact map.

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
                         synthetic (8 sym)   real NASDAQ (8,891 sym)   real, 1 busy symbol
throughput               ~15 M msg/s         ~2.5 M msg/s             ~7.7 M msg/s
mean ns/msg              ~64 ns              ~400 ns                  ~130 ns
```
(unpinned, so throughput varies run-to-run; the Linux pass pins the core.)

The real full-universe number is ~7× slower than the 8-symbol synthetic — not
because the code regressed, but because real data is 8,891 symbols of cent-sparse,
overflow-heavy books (see [Real-data validation](#real-data-validation)). Per-op
nanosecond percentiles are **timer-quantized** on this platform (p50 = 41.7 ns =
one timebase tick) and must not be quoted as book-op latency; the real per-op tail
is the Linux `rdtscp` pass.

**Window-size sweep (real data, why smaller wins here).** Bigger flat window →
fewer overflow adds but *lower* throughput, because the per-message cost is
dominated by `advance_best` scanning cent-sparse array slots, which grows with the
window (`init` is one-time and amortized):

| window/side | overflow adds | throughput | peak RSS |
|---|---|---|---|
| $0.10 (1024) | 1.24 M | 10.5 M msg/s | 0.7 GB |
| $0.41 (4096, default) | 0.63 M | 5.9 M msg/s | 1.4 GB |
| $3.28 (32768) | 0.12 M | 1.5 M msg/s | 2.6 GB |
| $13.10 (131072) | 0.06 M | 0.4 M msg/s | 3.0 GB |

The classic "flat array beats `std::map`" result assumes a **single liquid
instrument with a dense near-touch range**. Real multi-symbol ITCH at 1/10000-tick
granularity violates that, which is the honest, non-obvious takeaway. The clear
next optimization is an **occupied-level bitmap** (find-next-set-bit for
`advance_best`, O(1) instead of scanning cent-gaps), which would make wide windows
cheap and let the array win again — a hypothesis the Linux perf pass can confirm by
attributing the tail to those scans.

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

Real spec: NASDAQ TotalView-ITCH 5.0. Real data: NASDAQ posts full-day historical
samples (multi-GB `.gz`). Pull a bounded prefix — the file starts at session open,
so a prefix is a valid from-start capture, and `head -c` self-terminates the
download:

```bash
URL="https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/12302019.NASDAQ_ITCH50.gz"
curl -sS -r 0-250000000 "$URL" | gzip -dc | head -c 600000000 > real_itch.bin
./build/bin/diag        real_itch.bin   # price distribution, stubs, busiest symbols
./build/bin/replay_naive real_itch.bin  # Phase 1 invariants
./build/bin/diff         real_itch.bin  # Phase 2a exact reconstruction
./build/bin/bench        real_itch.bin --warmup 2000000
```

Because that data can't be committed and rotates, `gen_sample` also emits a
**correctly framed, big-endian ITCH 5.0 stream** of the handled message types,
keeping its own model of live orders so every `E/C/X/D/U` targets a real resting
order and shares stay non-negative. It is a stand-in for wiring up the pipeline
without proprietary data; the generator writes bytes and the parser reads them
independently, so the diff is a real test, not a tautology. But note the synthetic
feed's tight price bands hide every one of the
[real-data bugs](#real-data-validation) — real data is where this was actually
validated.

## Layout

```
include/itch/   endian, messages, parser, mapped_file, order_pool, id_map,
                book_naive, book_fast, timer, hist         (header-only engine)
src/            gen_sample, replay_naive, diff, bench, diag (the tools)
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
