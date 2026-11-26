#!/usr/bin/env bash
# One-shot reproduction: build, unit-test, get a feed, validate Phase 1
# invariants, prove the optimized book matches the reference (Phase 2a), and
# run the latency/throughput harness (Phase 2b). Anyone can clone and run this.
#
# Synthetic:  scripts/reproduce.sh [MESSAGES] [SYMBOLS] [SEED]
# Real file:  scripts/reproduce.sh /path/to/real_itch.bin
# On Linux add core pinning:  CPU=3 scripts/reproduce.sh ...
set -euo pipefail
cd "$(dirname "$0")/.."

echo "### build"
./build.sh >/dev/null
echo

echo "### unit tests"
./build/bin/test_all
echo

# If arg 1 is an existing file, treat it as a real ITCH capture; else generate.
if [ -f "${1:-}" ]; then
  FILE="$1"
  STRIDE="--full-stride 200"   # per-message full snapshots are slow on wide real books
  WARMUP=2000000
  echo "### using real ITCH file: $FILE"
  ./build/bin/diag "$FILE" | sed -n '1,4p'
else
  MSGS="${1:-1000000}"; SYMS="${2:-8}"; SEED="${3:-42}"; FILE="itch_sample.bin"
  STRIDE=""; WARMUP=$((MSGS/5))
  echo "### generate synthetic feed ($MSGS msgs, $SYMS symbols)"
  echo "    (pass a real NASDAQ/Databento ITCH file as arg 1 to validate live data)"
  ./build/bin/gen_sample --out "$FILE" --messages "$MSGS" --symbols "$SYMS" --seed "$SEED"
fi
echo

echo "### PHASE 1 -- naive replay + invariants"
./build/bin/replay_naive "$FILE"
echo

echo "### PHASE 2a -- optimized vs reference (exact diff)"
./build/bin/diff "$FILE" $STRIDE
echo

echo "### PHASE 2b -- latency / throughput"
PIN=""
if [ -n "${CPU:-}" ]; then PIN="--cpu ${CPU}"; fi
./build/bin/bench "$FILE" --warmup "$WARMUP" $PIN
