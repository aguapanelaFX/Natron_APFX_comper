#!/bin/bash
# Makes the optional AI pack of APFX_AllTracker for Windows: one zip with the folder "alltracker".
#   make_pack.sh <folder with alltracker_encoder.onnx and alltracker_window.onnx> <output folder>
# The models come from export_onnx.py. The runtime (ONNX Runtime with DirectML) and the Visual C++ files are taken
# from their Python packages: nothing else of those is used, and no Python is needed to run the pack.
# To install: unzip into %LOCALAPPDATA%\SOLVFX (so that %LOCALAPPDATA%\SOLVFX\alltracker exists).
set -e
M=$(cd "$1" && pwd); mkdir -p "$2"; O=$(cd "$2" && pwd); HERE=$(cd "$(dirname "$0")/../.." && pwd)
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
cat > "$T/need.txt" <<R
onnxruntime-directml==1.24.4
msvc-runtime==14.51.36231
R
python3 -m pip download -r "$T/need.txt" --no-deps --platform win_amd64 --python-version 312 --only-binary=:all: -d "$T" > /dev/null
for w in "$T"/*.whl; do python3 -m zipfile -e "$w" "$T/x"; done
D="$T/alltracker"; mkdir -p "$D/licences"
cp "$M/alltracker_encoder.onnx" "$M/alltracker_window.onnx" "$D/"
cp "$T/x/onnxruntime/capi/onnxruntime.dll" "$T/x/onnxruntime/capi/DirectML.dll" "$D/"
for f in msvcp140 msvcp140_1 vcruntime140 vcruntime140_1; do cp "$(find "$T/x" -path '*Scripts*' -name "$f.dll" | head -1)" "$D/"; done
cp "$HERE/tools/license/components/LICENSE-AllTracker.txt" "$D/licences/AllTracker.txt"
cp "$T/x/onnxruntime/LICENSE" "$D/licences/ONNXRuntime.txt"
cp "$T/x/onnxruntime/ThirdPartyNotices.txt" "$D/licences/ONNXRuntime-ThirdPartyNotices.txt"
cat > "$D/README.txt" <<R
AI pack for APFX_AllTracker (SOLVFX, AGUAPANELA FX)

Install: put this folder "alltracker" into   %LOCALAPPDATA%\\SOLVFX
(paste %LOCALAPPDATA% into the address line of the Explorer; make the folder SOLVFX if it is not there)
or anywhere else, and choose it in the node under "AI".
Remove: delete the folder.

Contents
  alltracker_encoder.onnx, alltracker_window.onnx   the AllTracker model by Adam W. Harley et al., ICCV 2025, MIT licence
  onnxruntime.dll                                   ONNX Runtime by Microsoft, MIT licence
  DirectML.dll, msvcp140*.dll, vcruntime140*.dll    redistributable files by Microsoft
Works on Windows 10 (1903) or newer with any graphics card for DirectX 12.
R
sed -i 's/$/\r/' "$D/README.txt"
rm -f "$O/APFX_AllTracker_AI_pack_Windows.zip"
(cd "$T" && python3 - "$O/APFX_AllTracker_AI_pack_Windows.zip" <<'P'
import os,sys,zipfile
z=zipfile.ZipFile(sys.argv[1],'w',zipfile.ZIP_DEFLATED,compresslevel=9)
for d,_,f in sorted(os.walk('alltracker')):
    for n in sorted(f): z.write(os.path.join(d,n))
z.close()
P
)
ls -la "$O/APFX_AllTracker_AI_pack_Windows.zip"
