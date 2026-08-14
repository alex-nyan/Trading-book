#!/usr/bin/env bash
# One-shot reproduction: build, unit-test, generate a feed, validate Phase 1
# invariants, prove the optimized book matches the reference (Phase 2a), and
# run the latency/throughput harness (Phase 2b). Anyone can clone and run this.
#
# Usage:  scripts/reproduce.sh [MESSAGES] [SYMBOLS] [SEED]
# On Linux add core pinning:  CPU=3 scripts/reproduce.sh
set -euo pipefail
cd "$(dirname "$0")/.."

MSGS="${1:-1000000}"
SYMS="${2:-8}"
SEED="${3:-42}"
FILE="itch_sample.bin"

echo "### build"
./build.sh >/dev/null
echo

echo "### unit tests"
./build/bin/test_all
echo

echo "### generate synthetic feed ($MSGS msgs, $SYMS symbols)"
echo "    (replace with a real NASDAQ/Databento ITCH file to validate against live data)"
./build/bin/gen_sample --out "$FILE" --messages "$MSGS" --symbols "$SYMS" --seed "$SEED"
echo

echo "### PHASE 1 -- naive replay + invariants"
./build/bin/replay_naive "$FILE"
echo

echo "### PHASE 2a -- optimized vs reference (exact diff)"
./build/bin/diff "$FILE"
echo

echo "### PHASE 2b -- latency / throughput"
PIN=""
if [ -n "${CPU:-}" ]; then PIN="--cpu ${CPU}"; fi
./build/bin/bench "$FILE" --warmup $((MSGS/5)) $PIN
