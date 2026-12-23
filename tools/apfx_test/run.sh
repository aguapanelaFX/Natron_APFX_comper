#!/bin/sh
# Compares the APFX nodes of a reference build with the ones built now: run.sh <reference APFX.ofx> [width]
cd "$(dirname "$0")/../.." || exit 1
make -B -C Plugins/APFX OFX_ROOT=../../libs/OpenFX > /dev/null || exit 1
g++ -O2 -std=c++17 -w -Ilibs/OpenFX/include tools/apfx_test/node_test.cpp -o /tmp/apfx_node_test -ldl -pthread || exit 1
/tmp/apfx_node_test "$1" Plugins/APFX/build-Linux-x86-64/APFX.ofx "${2:-960}"
