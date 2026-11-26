cmake_minimum_required(VERSION 3.20)
project(itch_book LANGUAGES CXX)

# Standard build for the Linux measurement box (perf, core pinning, rdtscp).
# On macOS `./build.sh` is the zero-dependency path; this file is what you use
# on Linux to also pull in hdr_histogram_c / Catch2 / Google Benchmark.

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# Release: -O3 -march=native. Debug: sanitizers on.
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -DNDEBUG")
set(CMAKE_CXX_FLAGS_DEBUG   "-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined")
set(CMAKE_EXE_LINKER_FLAGS_DEBUG "-fsanitize=address,undefined")

add_library(itch INTERFACE)
target_include_directories(itch INTERFACE ${CMAKE_SOURCE_DIR}/include)
target_compile_options(itch INTERFACE -Wall -Wextra)

foreach(tool gen_sample replay_naive diff bench diag)
  add_executable(${tool} src/${tool}.cpp)
  target_link_libraries(${tool} PRIVATE itch)
endforeach()

enable_testing()
add_executable(test_all tests/test_all.cpp)
target_link_libraries(test_all PRIVATE itch)
add_test(NAME unit COMMAND test_all)

# ---- Optional deps (OFF by default so configure works offline) -------------
# hdr_histogram_c : bounded-memory live latency capture (drop-in for hist.hpp
#                   on the measurement box). Google Benchmark / Catch2 for
#                   component microbenchmarks and a richer test runner.
option(WITH_HDR "Fetch hdr_histogram_c" OFF)
option(WITH_BENCHMARK "Fetch Google Benchmark" OFF)
option(WITH_CATCH2 "Fetch Catch2" OFF)

if(WITH_HDR OR WITH_BENCHMARK OR WITH_CATCH2)
  include(FetchContent)
endif()

if(WITH_HDR)
  FetchContent_Declare(hdr GIT_REPOSITORY https://github.com/HdrHistogram/HdrHistogram_c.git
                           GIT_TAG 0.11.8)
  FetchContent_MakeAvailable(hdr)
  target_link_libraries(bench PRIVATE hdr_histogram_static)
  target_compile_definitions(bench PRIVATE ITCH_HAVE_HDR=1)
endif()

if(WITH_BENCHMARK)
  FetchContent_Declare(benchmark GIT_REPOSITORY https://github.com/google/benchmark.git
                                 GIT_TAG v1.9.1)
  set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(benchmark)
endif()

if(WITH_CATCH2)
  FetchContent_Declare(Catch2 GIT_REPOSITORY https://github.com/catchorg/Catch2.git
                              GIT_TAG v3.7.1)
  FetchContent_MakeAvailable(Catch2)
endif()
