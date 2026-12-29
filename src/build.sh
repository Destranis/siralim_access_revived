#!/usr/bin/env bash
# Builds the Windows DLL and the test suites on macOS (or Linux) with MinGW-w64.
# Same flags as build.bat: -static keeps the DLL free of MinGW runtime DLLs.
# Tests that need Windows run under Wine when it is available.
set -u
cd "$(dirname "$0")"

CXX=${MINGW_CXX:-x86_64-w64-mingw32-g++}
if ! command -v "$CXX" >/dev/null 2>&1; then
    echo "MinGW-w64 g++ not found. Install it (brew install mingw-w64) or set MINGW_CXX." >&2
    exit 1
fi

status=0

echo "Building version.dll with $CXX..."
"$CXX" -std=c++17 -O2 -shared -static -static-libgcc -static-libstdc++ \
    -DWIN32 -D_WINDOWS -o version.dll version_proxy.cpp \
    -lwinmm -luser32 -ladvapi32 -lversion -lole32 || status=1
[ -f version.dll ] && echo "BUILD OK"

echo
echo "Building tests..."
"$CXX" -std=c++17 -O2 -static -static-libgcc -static-libstdc++ \
    -DWIN32 -D_WINDOWS -o tests.exe tests.cpp -lwinmm || status=1
"$CXX" -std=c++17 -O2 -static -static-libgcc -static-libstdc++ \
    -o speech_tests.exe speech_tests.cpp -lole32 || status=1

# graph_tests and nav_tests use the standard library only, so build them for the host.
CXX_HOST=${CXX_HOST:-c++}
"$CXX_HOST" -std=c++17 -O2 -o graph_tests graph_tests.cpp || status=1
"$CXX_HOST" -std=c++17 -O2 -o nav_tests nav_tests.cpp || status=1

echo
echo "Running graph_tests..."
[ -x ./graph_tests ] && ./graph_tests || status=1
echo "Running nav_tests..."
[ -x ./nav_tests ] && ./nav_tests || status=1

# Wine is optional. Set WINE to the wine binary if it is not on PATH.
WINE=${WINE:-wine}
if command -v "$WINE" >/dev/null 2>&1; then
    echo "Running tests.exe under Wine..."
    "$WINE" ./tests.exe || status=1
    echo "Running speech_tests.exe under Wine..."
    "$WINE" ./speech_tests.exe || status=1
else
    echo "Wine not found: skipped tests.exe and speech_tests.exe (they run on Windows)."
fi

[ "$status" -eq 0 ] && echo "ALL OK" || echo "SOME STEPS FAILED"
exit "$status"
