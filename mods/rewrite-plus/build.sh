#!/bin/sh
# sh build.sh [probe|mod] -> build/d3d9.dll (32-bit) with llvm-mingw.
set -e
cd "$(dirname "$0")"
: "${TC:?Set TC to the bin folder of llvm-mingw, for example TC=/c/llvm-mingw/bin}"
WHAT="${1:-mod}"
mkdir -p build
python tools/gen_wrappers.py "$TC/../include/d3d9.h" src/d3d9_base.h
if [ -f src/shaders.hlsl ]; then python - <<'PY'
src = open("src/shaders.hlsl", encoding="utf-8").read()
open("src/shaders_gen.h", "w", encoding="utf-8").write(
    "// AUTO-GENERATED from shaders.hlsl by build.sh\n#pragma once\nstatic const char kShaderSource[] = R\"HLSL(" + src + ")HLSL\";\n")
PY
fi
"$TC/i686-w64-mingw32-clang++" -std=c++17 -O2 -shared -static \
    -Wno-microsoft-exception-spec -Wno-unused \
    -o build/d3d9.dll src/$WHAT.cpp src/d3d9.def \
    -Wl,--kill-at -luuid -lgdi32 -lole32 -lshell32 -lwinmm -lwindowscodecs -lpsapi
echo "built build/d3d9.dll ($WHAT)"
