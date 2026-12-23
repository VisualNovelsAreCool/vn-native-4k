#!/bin/sh
# Builds build/version.dll (64-bit) with llvm-mingw
set -e; cd "$(dirname "$0")"
: "${TC:?Set TC to the bin folder of llvm-mingw, for example TC=/c/llvm-mingw/bin}"
mkdir -p build
{ echo "LIBRARY version.dll"; echo EXPORTS; for n in GetFileVersionInfoA GetFileVersionInfoByHandle GetFileVersionInfoExA GetFileVersionInfoExW GetFileVersionInfoSizeA GetFileVersionInfoSizeExA GetFileVersionInfoSizeExW GetFileVersionInfoSizeW GetFileVersionInfoW VerFindFileA VerFindFileW VerInstallFileA VerInstallFileW VerLanguageNameA VerLanguageNameW VerQueryValueA VerQueryValueW; do echo "  $n=fwd_$n"; done; } > build/version.def
"$TC/x86_64-w64-mingw32-clang++" -std=c++17 -O2 -Wall -Wno-misleading-indentation -shared -static -s -o build/version.dll src/mod.cpp build/version.def -luser32
echo built
