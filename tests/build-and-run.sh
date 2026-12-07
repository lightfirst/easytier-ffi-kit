#!/usr/bin/env bash
# Build and run the three host tests against the mock easytier-ffi.
# Needs only a C++17 compiler (g++ or clang++) and a POSIX shell.
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"
BUILD="${BUILD:-build/tests}"
rm -rf "$BUILD"
mkdir -p "$BUILD/net/online" "$BUILD/util"

# The sources include <net/online/*.h> and <util/log.h>: lay the headers out
# the way the include paths expect, using the stubs for the project headers.
cp src/*.h "$BUILD/net/online/"
cp tests/stub/util/log.h tests/stub/util/net_utils.h "$BUILD/util/"

CXX="${CXX:-g++}"
CXXFLAGS="-std=c++20 -I$BUILD"
# macOS needs no -ldl; Linux does
DL=""; [ "$(uname)" = "Linux" ] && DL="-ldl"

echo "== mock easytier-ffi"
"$CXX" $CXXFLAGS -shared -fPIC tests/mock_easytier_ffi.cpp -o "$BUILD/mock_easytier_ffi.so"

run() {
        local name="$1"; shift
        echo "== $name"
        "$CXX" $CXXFLAGS "$@" -o "$BUILD/$name" $DL
        (cd "$BUILD" && "./$name")
}

run test_et_dataplane tests/test_et_dataplane.cpp src/et_dataplane.cpp
run test_easytier_net tests/test_easytier_net.cpp src/easytier_net.cpp src/et_dataplane.cpp
run test_online tests/test_online.cpp src/online.cpp src/easytier_net.cpp src/et_dataplane.cpp

echo "all three host tests passed"
