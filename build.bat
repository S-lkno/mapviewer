@echo off
rem Build script for Windows (MinGW-w64 in PATH)
setlocal
if not exist build mkdir build
if not exist dist mkdir dist

windres -I res res\app.rc -O coff -o build\app.res || exit /b 1
g++ -O2 -Wall -mwindows -static -o dist\mapviewer64.exe src\mapviewer.cpp build\app.res -lgdiplus -lole32 -luuid -lshell32 -lcomdlg32 -lcomctl32 || exit /b 1
echo Built dist\mapviewer64.exe
