#!/bin/sh
# Checks of the Gaussian splats. Arguments: splat files to damage (optional). OPT="-O1 -g -fsanitize=address,undefined"
cd "$(dirname "$0")/../.." || exit 1
O=$(mktemp -d)
D=Engine/Solv3D
gcc -O2 -w -c $D/zstd/zstddeclib.c -o "$O/z.o" && echo '#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "Engine/Solv3D/stb_image.h"
#include "Engine/Solv3D/stb_image_write.h"' > "$O/stb.cpp" &&
g++ -std=c++17 ${OPT:--O2} -w -pthread -I. -IEngine tools/splat_test/splat_test.cpp $D/SolvSplats.cpp $D/SolvSplatRender.cpp $D/SolvSplatOps.cpp $D/SolvSplatTrace.cpp $D/SolvSplatGltf.cpp $D/SolvScanline.cpp $D/SolvFog.cpp $D/SolvScene.cpp $D/Deep/SolvDeep.cpp $D/Deep/SolvDeepOps.cpp "$O/stb.cpp" "$O/z.o" -o "$O/t" && ASAN_OPTIONS=allocator_may_return_null=1 "$O/t" "$@"
