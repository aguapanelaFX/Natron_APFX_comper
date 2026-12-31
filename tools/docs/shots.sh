#!/bin/sh
# Makes the pictures of the manual again: shots.sh (needs python3 with numpy, opencv, cairocffi)
cd "$(dirname "$0")/../.." || exit 1
O=${1:-$(mktemp -d)}; D=Documentation/source/_static/img; mkdir -p "$D"
make -C Plugins/APFX OFX_ROOT=../../libs/OpenFX > /dev/null || exit 1
python3 tools/docs/plates.py "$O" && g++ -std=c++17 -O2 -w -pthread -I. -Ilibs/OpenFX/include tools/docs/shots.cpp Engine/Solv3D/Deep/SolvDeep.cpp Engine/Solv3D/Deep/SolvDeepOps.cpp -o "$O/shots" -ldl && "$O/shots" Plugins/APFX/build-Linux-x86-64/APFX.ofx "$O" || exit 1
python3 - "$O" "$D" <<'P'
import sys, glob, os, cv2
for f in glob.glob(sys.argv[1] + '/*.ppm'): cv2.imwrite(sys.argv[2] + '/' + os.path.basename(f)[:-3] + 'jpg', cv2.resize(cv2.imread(f)[36:-36, 64:-64], (960, 540), interpolation=cv2.INTER_AREA), [cv2.IMWRITE_JPEG_QUALITY, 86])
P
