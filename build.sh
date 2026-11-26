#!/usr/bin/env bash
# Direct clang++/g++ build -- works today on macOS (Apple clang) with no extra
# tooling. The CMake build (CMakeLists.txt) is the path for the Linux
# measurement box (hdr_histogram, Google Benchmark, perf). Both build the same
# sources.
set -euo pipefail
cd "$(dirname "$0")"

CXX="${CXX:-c++}"
ARCH="$(uname -m)"
if [ "$ARCH" = "x86_64" ]; then
  ARCHFLAG="-march=native"
else
  ARCHFLAG="-mcpu=native"   # Apple Silicon / arm64
fi

REL="-std=c++20 -O3 $ARCHFLAG -Wall -Wextra -Iinclude"

# Sanitizer flags. NOTE: Apple clang's ASan runtime hangs at process startup on
# current macOS builds (Darwin 25.x) -- reproducible with a bare "hello world",
# so it is not this code. Tests therefore build WITHOUT sanitizers by default so
# they run here. On the Linux measurement box, `SANITIZE=1 ./build.sh` builds the
# ASan+UBSan variant, which runs normally there.
if [ "${SANITIZE:-0}" = "1" ]; then
  TESTFLAGS="-std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Iinclude"
  TESTNOTE="(ASan+UBSan)"
else
  TESTFLAGS="-std=c++20 -O1 -g -Wall -Wextra -Iinclude"
  TESTNOTE="(plain; set SANITIZE=1 for ASan+UBSan on Linux)"
fi

mkdir -p build/bin
echo "compiler: $($CXX --version | head -1)"
echo "arch:     $ARCH  ($ARCHFLAG)"

for t in gen_sample replay_naive diff bench diag; do
  echo "  CXX  build/bin/$t"
  $CXX $REL "src/$t.cpp" -o "build/bin/$t"
done

echo "  CXX  build/bin/test_all  $TESTNOTE"
$CXX $TESTFLAGS tests/test_all.cpp -o build/bin/test_all

echo "build OK -> build/bin/"
