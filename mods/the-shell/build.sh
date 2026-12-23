#!/bin/sh
# Builds build/d3d11.dll (64-bit) with llvm-mingw.  Usage: sh build.sh [probe|mod]
set -e
cd "$(dirname "$0")"
: "${TC:?Set TC to the bin folder of llvm-mingw, for example TC=/c/llvm-mingw/bin}"
WHAT="${1:-mod}"
mkdir -p build
python -I - <<'PY'
names = """CreateDirect3D11DeviceFromDXGIDevice CreateDirect3D11SurfaceFromDXGISurface D3D11CoreCreateDevice
D3D11CoreCreateLayeredDevice D3D11CoreGetLayeredDeviceSize D3D11CoreRegisterLayers D3D11CreateDeviceForD3D12
D3D11On12CreateDevice D3DKMTCloseAdapter D3DKMTCreateAllocation D3DKMTCreateContext D3DKMTCreateDevice
D3DKMTCreateSynchronizationObject D3DKMTDestroyAllocation D3DKMTDestroyContext D3DKMTDestroyDevice
D3DKMTDestroySynchronizationObject D3DKMTEscape D3DKMTGetContextSchedulingPriority D3DKMTGetDeviceState
D3DKMTGetDisplayModeList D3DKMTGetMultisampleMethodList D3DKMTGetRuntimeData D3DKMTGetSharedPrimaryHandle D3DKMTLock
D3DKMTOpenAdapterFromHdc D3DKMTOpenResource D3DKMTPresent D3DKMTQueryAdapterInfo D3DKMTQueryAllocationResidency
D3DKMTQueryResourceInfo D3DKMTRender D3DKMTSetAllocationPriority D3DKMTSetContextSchedulingPriority
D3DKMTSetDisplayMode D3DKMTSetDisplayPrivateDriverFormat D3DKMTSetGammaRamp D3DKMTSetVidPnSourceOwner
D3DKMTSignalSynchronizationObject D3DKMTUnlock D3DKMTWaitForSynchronizationObject D3DKMTWaitForVerticalBlankEvent
D3DPerformance_BeginEvent D3DPerformance_EndEvent D3DPerformance_GetStatus D3DPerformance_SetMarker
EnableFeatureLevelUpgrade OpenAdapter10 OpenAdapter10_2""".split()
with open("build/d3d11.def", "w") as f:
    f.write("LIBRARY d3d11.dll\nEXPORTS\n  D3D11CreateDevice\n  D3D11CreateDeviceAndSwapChain\n")
    for n in names: f.write(f"  {n}=fwd_{n}\n")
PY
if [ -f src/shaders.hlsl ]; then
python -I - <<'PY'
src = open("src/shaders.hlsl", encoding="utf-8").read()
open("src/shaders_gen.h", "w", encoding="utf-8").write(
    "// AUTO-GENERATED from shaders.hlsl by build.sh\n#pragma once\nstatic const char kShaderSource[] = R\"HLSL(" + src + ")HLSL\";\n")
PY
fi
"$TC/x86_64-w64-mingw32-clang++" -std=c++17 -O2 -fno-omit-frame-pointer -shared -static \
    -Wno-microsoft-exception-spec -Wno-unused -Wno-writable-strings \
    -o build/d3d11.dll src/$WHAT.cpp build/d3d11.def \
    -Wl,--kill-at -luuid -ldxguid -lgdi32 -lole32 -lshell32 -lwinmm -luser32
echo "built build/d3d11.dll ($WHAT)"
