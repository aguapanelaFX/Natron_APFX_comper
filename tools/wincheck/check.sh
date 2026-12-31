#!/bin/sh
# Syntax check with the Windows compiler (mingw), with windows.h in front, of the code that needs no Qt.
# Finds names that the Windows headers take (near, far, small...). Run before a build.
cd "$(dirname "$0")/../.." || exit 1
CXX=x86_64-w64-mingw32-g++
INC="-I. -IEngine -IEngine/Solv3D -IEngine/Solv3D/CamTrack -IGlobal -IGlobal/gladRel/include -Ilibs/Eigen3 -idirafter /usr/include"
bad=0
for f in Engine/SolvfxHalf.cpp Engine/Solv3D/SolvScene.cpp Engine/Solv3D/SolvScanline.cpp Engine/Solv3D/SolvSplats.cpp Engine/Solv3D/SolvSplatRender.cpp Engine/Solv3D/SolvSplatOps.cpp Engine/Solv3D/SolvParticles.cpp Engine/Solv3D/SolvFog.cpp Engine/Solv3D/SolvSplatTrace.cpp Engine/Solv3D/SolvSplatGltf.cpp Engine/Solv3D/SolvFbx.cpp Gui/Solv3D/SolvSplatGL.cpp Engine/Solv3D/SolvGpuRaster.cpp \
         Engine/Solv3D/SolvEditGeo.cpp Engine/Solv3D/SolvSurveyGeo.cpp Engine/Solv3D/CamTrack/*.cpp Engine/Solv3D/Deep/*.cpp; do
    out=$($CXX -std=gnu++17 -fsyntax-only -w -D__NATRON_WIN32__ -DNOMINMAX -DGLOG_NO_ABBREVIATED_SEVERITIES -include windows.h $INC "$f" 2>&1 | grep -E "error" | head -3)
    if [ -n "$out" ]; then echo "$f"; echo "$out"; bad=1; else echo "ok $f"; fi
done
OFX="-Ilibs/OpenFX/include -Ilibs/OpenFX/Support/include -Ilibs/OpenFX/Support/Plugins/include -Ilibs/OpenFX/include/nuke -IPlugins/APFX/Common -IPlugins/APFX/Defocus -IPlugins/APFX/Noise"
DEF="-DWIN32 -D_WINDOWS -DNOMINMAX -DOFX_EXTENSIONS_NUKE -DOFX_EXTENSIONS_NATRON -DOFX_EXTENSIONS_VEGAS -DOFX_SUPPORTS_PARAMETRIC -DOFX_SUPPORTS_MULTITHREAD -DOFX_SUPPORTS_OPENGLRENDER -DOFX_SUPPORTS_DIALOG -DOFX_EXTENSIONS_RESOLVE"
for f in Plugins/APFX/*/*.cpp; do
    out=$($CXX -std=c++11 -fsyntax-only -w $DEF -include windows.h $OFX "$f" 2>&1 | grep -E "error" | head -3)
    if [ -n "$out" ]; then echo "$f"; echo "$out"; bad=1; fi
done
# the files that need Qt: names only
grep -nwE "(int|double|float|bool|auto|size_t|&|>) (near|far|small|interface|hyper)" $(git ls-files 'Engine/*.cpp' 'Engine/*.h' 'Gui/*.cpp' 'Gui/*.h' | grep -E "Solv" | grep -v stb_) | grep -vE ":[0-9]+: *(//|\*)" && bad=1
exit $bad
