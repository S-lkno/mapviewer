# Offline Map Viewer - MinGW cross build
CXX64      ?= x86_64-w64-mingw32-g++
CXX32      ?= i686-w64-mingw32-g++
WINDRES64  ?= x86_64-w64-mingw32-windres
WINDRES32  ?= i686-w64-mingw32-windres

CXXFLAGS ?= -O2 -Wall -mwindows -static
LDLIBS   := -lgdiplus -lole32 -luuid -lshell32 -lcomdlg32 -lcomctl32
SRC      := src/mapviewer.cpp
RC       := res/app.rc

all: dist/mapviewer64.exe dist/mapviewer32.exe

build:
	mkdir -p build dist

build/app64.res: $(RC) res/app.ico | build
	$(WINDRES64) -I res $(RC) -O coff -o $@

build/app32.res: $(RC) res/app.ico | build
	$(WINDRES32) -I res $(RC) -O coff -o $@

dist/mapviewer64.exe: $(SRC) build/app64.res | build
	$(CXX64) $(CXXFLAGS) -o $@ $(SRC) build/app64.res $(LDLIBS)

dist/mapviewer32.exe: $(SRC) build/app32.res | build
	$(CXX32) $(CXXFLAGS) -o $@ $(SRC) build/app32.res $(LDLIBS)

clean:
	rm -rf build dist

.PHONY: all clean
