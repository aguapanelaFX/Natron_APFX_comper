#!/bin/sh
# Tests of the deep code. Needs the OpenEXR library (only for the tests)
cd "$(dirname "$0")/../.." || exit 1
g++ ${OPT:--O2} -std=c++17 -w -pthread -I. $(pkg-config --cflags OpenEXR Imath) tools/deep_test/deep_test.cpp Engine/Solv3D/Deep/SolvDeep.cpp Engine/Solv3D/Deep/SolvDeepExr.cpp Engine/Solv3D/Deep/SolvDeepOps.cpp $(pkg-config --libs OpenEXR Imath) -lz -o /tmp/solv_deep_test || exit 1
ASAN_OPTIONS=detect_leaks=0 /tmp/solv_deep_test
