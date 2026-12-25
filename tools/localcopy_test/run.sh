#!/bin/sh
# OPT="-O1 -g -fsanitize=thread" tools/localcopy_test/run.sh for the other checks
cd "$(dirname "$0")/../.." || exit 1
O=$(mktemp -d)
g++ -std=c++17 ${OPT:--O2} -w -fPIC -pthread -I. -IEngine -IGlobal $(pkg-config --cflags Qt5Core) tools/localcopy_test/test.cpp Engine/SolvfxLocalCopies.cpp \
    -o "$O/t" $(pkg-config --libs Qt5Core) && "$O/t"
