#!/bin/sh
# Checks of the 3D particles. run3d.sh [folder for pictures]. OPT="-O1 -g -fsanitize=address,undefined"
cd "$(dirname "$0")/../.." || exit 1
O=$(mktemp -d)
D=Engine/Solv3D
gcc -O2 -w -c $D/zstd/zstddeclib.c -o "$O/z.o" && echo '#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "Engine/Solv3D/stb_image.h"
#include "Engine/Solv3D/stb_image_write.h"' > "$O/stb.cpp" &&
g++ -std=c++17 ${OPT:--O2} -w -pthread -I. -IEngine tools/particle_test/test3d.cpp $D/SolvParticles.cpp $D/SolvFog.cpp $D/SolvSplats.cpp $D/SolvSplatRender.cpp $D/SolvSplatOps.cpp $D/SolvSplatTrace.cpp $D/SolvSplatGltf.cpp $D/SolvScanline.cpp $D/SolvScene.cpp $D/Deep/SolvDeep.cpp $D/Deep/SolvDeepOps.cpp "$O/stb.cpp" "$O/z.o" -o "$O/t" && "$O/t" "$@"
