#!/bin/sh
# Checks of Inpaint. OPT="-O1 -g -fsanitize=address" for the test program (not the plug-in)
cd "$(dirname "$0")/../.." || exit 1
make -C Plugins/APFX OFX_ROOT=../../libs/OpenFX > /dev/null || exit 1
O=$(mktemp -d)
g++ -std=c++17 ${OPT:--O3 -fno-math-errno} -w -pthread -I. -IPlugins/APFX/Common -Ilibs/OpenFX/include tools/inpaint_test/node_test.cpp -o "$O/t" -ldl && "$O/t" Plugins/APFX/build-Linux-x86-64/APFX.ofx
