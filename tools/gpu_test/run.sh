#!/bin/sh
# Checks of "use GPU if available": the same picture with and without it. run.sh [width] [a part of the name]
# Without a graphics card: install pocl (OpenCL on the processor) and set SOLVFX_GPU=cpu. The times say nothing then
cd "$(dirname "$0")/../.." || exit 1
make -C Plugins/APFX OFX_ROOT=../../libs/OpenFX > /dev/null || exit 1
O=$(mktemp -d)
g++ -std=c++17 -O2 -w -pthread -I. -Ilibs/OpenFX/include tools/gpu_test/gpu_test.cpp -o "$O/t" -ldl && "$O/t" Plugins/APFX/build-Linux-x86-64/APFX.ofx "$@"
