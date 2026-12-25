#!/usr/bin/env bash
# Build what the perf benchmarks run: `blot` for the Pi (cross.sh), plus the stage timer and
# the pixel hasher used by the parity check.
set -euo pipefail
cd "$(dirname "$0")/../.."
./cross.sh >/dev/null
INC=build/sysroot/usr/include
LIB=build/sysroot/usr/lib/aarch64-linux-gnu
FLAGS=(-target aarch64-linux-gnu.2.36 -mcpu=cortex_a53 -O2 -s -std=c++17 -isystem "$INC" -isystem "$INC/aarch64-linux-gnu")
zig c++ "${FLAGS[@]}" -o build/stages tests/perf/stages.cpp src/image.cpp "$LIB/libjpeg.a" "$LIB/libpng16.a" "$LIB/libz.a"
zig c++ "${FLAGS[@]}" -o build/pixhash tests/perf/pixhash.cpp "$LIB/libpng16.a" "$LIB/libz.a"
