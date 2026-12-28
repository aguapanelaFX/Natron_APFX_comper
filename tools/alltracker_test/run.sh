#!/bin/sh
# Checks of the APFX_AllTracker nodes on a clip: run.sh <clip folder> <first> <last> <ai|file.ai> <folder for pictures> [1: flat]
# What the clip folder has: see nodes.cpp. ai: runs the model, needs APFX_ALLTRACKER_PACK and APFX_ALLTRACKER_RUN
cd "$(dirname "$0")/../.." || exit 1
make -C Plugins/APFX OFX_ROOT=../../libs/OpenFX > /dev/null || exit 1
O=$(mktemp -d)
g++ -std=c++17 -O2 -w -pthread -I. -IPlugins/APFX/Common -Ilibs/OpenFX/include tools/alltracker_test/nodes.cpp -o "$O/t" -ldl && "$O/t" Plugins/APFX/build-Linux-x86-64/APFX.ofx "$@"
