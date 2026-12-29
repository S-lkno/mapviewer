#!/usr/bin/env bash
set -e
mkdir -p build dist
WINDRES64=${WINDRES64:-x86_64-w64-mingw32-windres}
WINDRES32=${WINDRES32:-i686-w64-mingw32-windres}
CXX64=${CXX64:-x86_64-w64-mingw32-g++}
CXX32=${CXX32:-i686-w64-mingw32-g++}
LIBS="-lgdiplus -lole32 -luuid -lshell32 -lcomdlg32 -lcomctl32"

$WINDRES64 -I res res/app.rc -O coff -o build/app64.res
$WINDRES32 -I res res/app.rc -O coff -o build/app32.res
$CXX64 -O2 -Wall -mwindows -static -o dist/mapviewer64.exe src/mapviewer.cpp build/app64.res $LIBS
$CXX32 -O2 -Wall -mwindows -static -o dist/mapviewer32.exe src/mapviewer.cpp build/app32.res $LIBS
echo "Built dist/mapviewer64.exe and dist/mapviewer32.exe"
