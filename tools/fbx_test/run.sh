#!/bin/sh
# Checks of the FBX reader. Argument: a folder with .fbx files and OBJ references (the 'data' folder of the ufbx sources)
cd "$(dirname "$0")/../.." || exit 1
O=$(mktemp -d)
gcc -O2 -w -c Engine/Solv3D/ufbx/ufbx.c -o "$O/u.o" &&
g++ -std=c++17 ${OPT:--O2} -w -pthread -I. -IEngine tools/fbx_test/fbx_test.cpp Engine/Solv3D/SolvFbx.cpp Engine/Solv3D/SolvScene.cpp "$O/u.o" -o "$O/t" && "$O/t" "$@"
