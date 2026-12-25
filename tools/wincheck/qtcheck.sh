#!/bin/sh
# Syntax check on Linux of the files that need Qt (Engine, Gui). Libraries that are not installed get an empty header,
# so that a missing one can not hide the errors after it. Usage: qtcheck.sh <files>
cd "$(dirname "$0")/../.." || exit 1
S=$(mktemp -d); mkdir -p "$S/openMVG"
echo '#define OPENMVG_VERSION_STRING "0"
#define OPENMVG_VERSION_MAJOR 0
#define OPENMVG_VERSION_MINOR 0
#define OPENMVG_VERSION_REVISION 0' > "$S/openMVG/version.hpp"
echo '#define SHIBOKEN_VERSION "0"
#define SHIBOKEN_MAJOR_VERSION 0
#define SHIBOKEN_MINOR_VERSION 0
#define SHIBOKEN_MICRO_VERSION 0' > "$S/sbkversion.h"
bad=0
for f in "$@"; do
    : > "$S/moc_$(basename "$f")"
    g++ -std=c++17 -fsyntax-only -I/tmp/mocstub -I"$S" -fPIC -w -DOFX_EXTENSIONS_NUKE -DOFX_EXTENSIONS_NATRON -DOFX_EXTENSIONS_TUTTLE -DOFX_EXTENSIONS_VEGAS -DOFX_SUPPORTS_PARAMETRIC -DOFX_SUPPORTS_OPENGLRENDER -DOFX_SUPPORTS_MULTITHREAD -DOFX_SUPPORTS_DIALOG \
        $(pkg-config --cflags Qt5Core Qt5Network Qt5Concurrent Qt5Widgets Qt5OpenGL cairo) $(python3-config --includes) \
        -I. -IEngine -IGui -IGlobal -Ilibs -Ilibs/OpenFX/include -Ilibs/OpenFX/HostSupport/include -Ilibs/OpenFX_extensions \
        -Ilibs/SequenceParsing -Ilibs/hopscotch-map/src -Ilibs/libtess -Ilibs/Eigen3 -IGlobal/gladRel/include "$f" > "$S/out" 2>&1
    r=$?
    if [ $r -ne 0 ]; then echo "PROBLEM $f"; grep error "$S/out" | head -6; bad=1; else echo "ok $f"; fi
done
exit $bad
