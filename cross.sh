#!/usr/bin/env bash
# Cross-compile blot for 64-bit Raspberry Pi OS (Trixie) from macOS with zig.
# jpeg, png, zlib and gpiod are linked statically from Debian's arm64
# packages, so the Pi needs nothing but glibc.
set -euo pipefail
cd "$(dirname "$0")"

MIRROR=https://deb.debian.org/debian/pool/main
DEBS=(
  libg/libgpiod/libgpiod-dev_2.2.1-2+deb13u1_arm64.deb
  libj/libjpeg-turbo/libjpeg62-turbo-dev_2.1.5-4_arm64.deb
  libp/libpng1.6/libpng-dev_1.6.48-1+deb13u6_arm64.deb
  z/zlib/zlib1g-dev_1.3.dfsg+really1.3.1-1+b1_arm64.deb
)
# The mirror drops a package when a newer build replaces it (zlib's went in 2026-12). The
# snapshot archive keeps every build under the dates it was current, so those come next.
SOURCES=(
  "$MIRROR"
  https://snapshot.debian.org/archive/debian/20261201T000000Z/pool/main
  https://snapshot.debian.org/archive/debian/20260601T000000Z/pool/main
)

SYSROOT=build/sysroot
if [ ! -d "$SYSROOT/usr/include" ]; then
  mkdir -p build/debs "$SYSROOT"
  for d in "${DEBS[@]}"; do
    f=build/debs/$(basename "$d")
    for src in "${SOURCES[@]}"; do
      [ -f "$f" ] || curl -fsSL -o "$f" "$src/$d" 2>/dev/null || rm -f "$f"
    done
    [ -f "$f" ] || { echo "cross.sh: cannot download $d" >&2; exit 1; }
    tar -xOf "$f" 'data.tar.*' | tar -xf - -C "$SYSROOT"
  done
fi

INC=$SYSROOT/usr/include
LIB=$SYSROOT/usr/lib/aarch64-linux-gnu
zig c++ -target aarch64-linux-gnu.2.36 -mcpu=cortex_a53 -O2 -s -std=c++17 -Wall -Wextra \
  -isystem "$INC" -isystem "$INC/aarch64-linux-gnu" \
  -o build/blot src/main.cpp src/image.cpp src/settings.cpp src/panel.cpp \
  "$LIB/libjpeg.a" "$LIB/libpng16.a" "$LIB/libz.a" "$LIB/libgpiod.a"
file build/blot
