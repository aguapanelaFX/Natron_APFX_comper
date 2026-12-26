#!/bin/sh
# Checks of Particles2D. run2d.sh [folder for pictures]
cd "$(dirname "$0")/../.." || exit 1
make -C Plugins/APFX OFX_ROOT=../../libs/OpenFX > /dev/null || exit 1
O=$(mktemp -d)
g++ -std=c++17 ${OPT:--O3 -fno-math-errno} -w -pthread -I. -IPlugins/APFX/Common -Ilibs/OpenFX/include tools/particle_test/test2d.cpp -o "$O/t" -ldl && "$O/t" Plugins/APFX/build-Linux-x86-64/APFX.ofx "$1"
