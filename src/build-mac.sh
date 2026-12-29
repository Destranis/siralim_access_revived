#!/usr/bin/env bash
# Builds the macOS (arm64) mod and Prism.
#
# Output: build-mac/libsiralimaccess.dylib and build-mac/libprism.dylib.
# Prism is built from its source (v0.18.4, the same version as the Windows redist).
# Set PRISM_SRC to an existing Prism checkout to skip the clone.
set -euo pipefail
cd "$(dirname "$0")"
ROOT=$(cd .. && pwd)
OUT="$ROOT/build-mac"
PRISM_SRC=${PRISM_SRC:-"$OUT/prism-src"}

if [ ! -f "$PRISM_SRC/build/libprism.dylib" ]; then
    if [ ! -d "$PRISM_SRC" ]; then
        echo "Cloning Prism v0.18.4..."
        git clone --depth 1 --branch v0.18.4 https://github.com/ethindp/prism "$PRISM_SRC"
    fi
    echo "Building Prism..."
    cmake -S "$PRISM_SRC" -B "$PRISM_SRC/build" -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_SHARED_LIBS=ON -DPRISM_ENABLE_TESTS=OFF -DPRISM_ENABLE_DEMOS=OFF
    cmake --build "$PRISM_SRC/build" -j"$(sysctl -n hw.ncpu)"
fi

mkdir -p "$OUT"
cp "$PRISM_SRC/build/libprism.dylib" "$OUT/libprism.dylib"

echo "Building libsiralimaccess.dylib..."
clang++ -std=c++17 -O2 -dynamiclib -arch arm64 \
    -I mac/shim -I . -I mac \
    -o "$OUT/libsiralimaccess.dylib" \
    version_proxy.cpp mac/mac_platform.cpp \
    -framework CoreGraphics -framework AudioToolbox -framework Foundation

echo "BUILD OK: $OUT/libsiralimaccess.dylib"
