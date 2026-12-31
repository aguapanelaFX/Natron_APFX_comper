#!/bin/sh
# Makes the fog pictures of the manual again: fog.sh (needs python3 with opencv)
cd "$(dirname "$0")/../.." || exit 1
O=${1:-$(mktemp -d)}; mkdir -p "$O"; tools/fog_test/presets.sh "$O/presets.h"
D=Engine/Solv3D
gcc -O2 -w -c $D/zstd/zstddeclib.c -o "$O/z.o" && echo '#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "Engine/Solv3D/stb_image.h"
#include "Engine/Solv3D/stb_image_write.h"' > "$O/stb.cpp" &&
g++ -std=c++17 -O2 -w -pthread -I. -IEngine -I"$O" tools/docs/fog.cpp $D/SolvFog.cpp $D/SolvSplats.cpp $D/SolvSplatRender.cpp $D/SolvSplatOps.cpp $D/SolvSplatTrace.cpp $D/SolvSplatGltf.cpp $D/SolvScanline.cpp $D/SolvScene.cpp $D/Deep/SolvDeep.cpp $D/Deep/SolvDeepOps.cpp "$O/stb.cpp" "$O/z.o" -o "$O/t" && "$O/t" "$O" || exit 1
python3 - "$O" Documentation/source/_static/img <<'P'
import sys, glob, os, cv2
for f in glob.glob(sys.argv[1] + '/fogbank*.ppm'): cv2.imwrite(sys.argv[2] + '/' + os.path.basename(f)[:-3] + 'jpg', cv2.resize(cv2.imread(f), (960, 540), interpolation=cv2.INTER_AREA), [cv2.IMWRITE_JPEG_QUALITY, 86])
P
