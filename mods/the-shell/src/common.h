// Shared helpers: logging, vtable / IAT patching, real d3d11 loading and export forwarding.
#pragma once
#define CINTERFACE
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <stdarg.h>
#include <stddef.h>

static char g_dir[MAX_PATH];      // game folder, with trailing backslash
static FILE* g_log = nullptr;
static CRITICAL_SECTION g_logCs;

static void LogOpen(const char* name) {
    InitializeCriticalSection(&g_logCs);
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%s%s", g_dir, name);
    g_log = fopen(p, "w");
}
static void Log(const char* fmt, ...) {
    if (!g_log) return;
    EnterCriticalSection(&g_logCs);
    fprintf(g_log, "[%8lu] ", GetTickCount() % 100000000);
    va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a);
    fputc('\n', g_log);
    fflush(g_log);
    LeaveCriticalSection(&g_logCs);
}

// Replace one vtable slot (shared by every object of that class). Returns the previous function.
template <class T>
static void PatchSlot(void* obj, size_t byteOffset, void* hook, T* orig) {
    void** vt = *(void***)obj;
    void** slot = (void**)((char*)vt + byteOffset);
    if (*slot == hook) return;
    DWORD old;
    VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &old);
    if (orig && !*orig) *orig = (T)*slot;
    *slot = hook;
    VirtualProtect(slot, sizeof(void*), old, &old);
}
#define VT_OFF(VtblType, member) offsetof(VtblType, member)

// Patch an import of `mod` (dll name case-insensitive). Returns the original function or null.
static void* PatchIat(HMODULE mod, const char* dll, const char* func, void* hook) {
    if (!mod) return nullptr;
    BYTE* base = (BYTE*)mod;
    auto dos = (IMAGE_DOS_HEADER*)base;
    auto nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return nullptr;
    for (auto imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; ++imp) {
        if (_stricmp((char*)(base + imp->Name), dll)) continue;
        auto names = (IMAGE_THUNK_DATA*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        auto addrs = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++addrs) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto ibn = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (strcmp((char*)ibn->Name, func)) continue;
            void* orig = (void*)addrs->u1.Function;
            DWORD old;
            VirtualProtect(&addrs->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
            addrs->u1.Function = (ULONG_PTR)hook;
            VirtualProtect(&addrs->u1.Function, sizeof(void*), old, &old);
            return orig;
        }
    }
    return nullptr;
}

// ---- real d3d11.dll -------------------------------------------------------------------------
static HMODULE g_realD3D11 = nullptr;
static HMODULE RealD3D11() {
    if (!g_realD3D11) {
        char p[MAX_PATH];
        GetSystemDirectoryA(p, MAX_PATH);   // SysWOW64 for a 32-bit process
        strcat(p, "\\d3d11.dll");
        g_realD3D11 = LoadLibraryA(p);
    }
    return g_realD3D11;
}

// Every export besides D3D11CreateDevice / D3D11CreateDeviceAndSwapChain is a plain jump to the real one.
#define FORWARD_LIST(X) \
    X(CreateDirect3D11DeviceFromDXGIDevice) X(CreateDirect3D11SurfaceFromDXGISurface) X(D3D11CoreCreateDevice) \
    X(D3D11CoreCreateLayeredDevice) X(D3D11CoreGetLayeredDeviceSize) X(D3D11CoreRegisterLayers) \
    X(D3D11CreateDeviceForD3D12) X(D3D11On12CreateDevice) X(D3DKMTCloseAdapter) X(D3DKMTCreateAllocation) \
    X(D3DKMTCreateContext) X(D3DKMTCreateDevice) X(D3DKMTCreateSynchronizationObject) X(D3DKMTDestroyAllocation) \
    X(D3DKMTDestroyContext) X(D3DKMTDestroyDevice) X(D3DKMTDestroySynchronizationObject) X(D3DKMTEscape) \
    X(D3DKMTGetContextSchedulingPriority) X(D3DKMTGetDeviceState) X(D3DKMTGetDisplayModeList) \
    X(D3DKMTGetMultisampleMethodList) X(D3DKMTGetRuntimeData) X(D3DKMTGetSharedPrimaryHandle) X(D3DKMTLock) \
    X(D3DKMTOpenAdapterFromHdc) X(D3DKMTOpenResource) X(D3DKMTPresent) X(D3DKMTQueryAdapterInfo) \
    X(D3DKMTQueryAllocationResidency) X(D3DKMTQueryResourceInfo) X(D3DKMTRender) X(D3DKMTSetAllocationPriority) \
    X(D3DKMTSetContextSchedulingPriority) X(D3DKMTSetDisplayMode) X(D3DKMTSetDisplayPrivateDriverFormat) \
    X(D3DKMTSetGammaRamp) X(D3DKMTSetVidPnSourceOwner) X(D3DKMTSignalSynchronizationObject) X(D3DKMTUnlock) \
    X(D3DKMTWaitForSynchronizationObject) X(D3DKMTWaitForVerticalBlankEvent) X(D3DPerformance_BeginEvent) \
    X(D3DPerformance_EndEvent) X(D3DPerformance_GetStatus) X(D3DPerformance_SetMarker) \
    X(EnableFeatureLevelUpgrade) X(OpenAdapter10) X(OpenAdapter10_2)

#define FWD_DECL(n) extern "C" void* fwd_ptr_##n = nullptr;
FORWARD_LIST(FWD_DECL)
#define FWD_STUB(n) \
    extern "C" __attribute__((naked)) void fwd_##n() { \
        __asm__ volatile("jmp *%0" ::"m"(fwd_ptr_##n)); }
FORWARD_LIST(FWD_STUB)
#define FWD_RESOLVE(n) fwd_ptr_##n = (void*)GetProcAddress(RealD3D11(), #n);
static void ResolveForwards() { FORWARD_LIST(FWD_RESOLVE) }

typedef HRESULT(WINAPI* PFN_CreateDevice)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT,
                                          UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
typedef HRESULT(WINAPI* PFN_CreateDeviceAndSwapChain)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT,
                                                      const D3D_FEATURE_LEVEL*, UINT, UINT, const DXGI_SWAP_CHAIN_DESC*,
                                                      IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*,
                                                      ID3D11DeviceContext**);

static void InitDir(HINSTANCE inst) {
    GetModuleFileNameA(inst, g_dir, MAX_PATH);
    char* s = strrchr(g_dir, '\\');
    if (s) s[1] = 0;
}

// ---- x64 inline hook: 5-byte jmp at `target` to a relay near the image, which jumps to `hook`.
// `len` bytes (whole instructions, no RIP-relative operands) must match `expect`; otherwise nothing
// is patched and nullptr is returned. Returns a trampoline that runs the original function.
static BYTE* AllocNear(BYTE* target, SIZE_T size) {
    SYSTEM_INFO si; GetSystemInfo(&si);
    ULONG_PTR gran = si.dwAllocationGranularity;
    for (LONG_PTR d = 0x10000000; d < 0x7F000000; d += (LONG_PTR)gran) {
        for (int sign = -1; sign <= 1; sign += 2) {
            ULONG_PTR a = ((ULONG_PTR)target + sign * d) & ~(gran - 1);
            void* p = VirtualAlloc((void*)a, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (p) return (BYTE*)p;
        }
    }
    return nullptr;
}
static void WriteAbsJmp(BYTE* at, void* to) {
    at[0] = 0xFF; at[1] = 0x25; *(DWORD*)(at + 2) = 0; *(void**)(at + 6) = to;
}
static void* InlineHook64(BYTE* target, int len, const BYTE* expect, void* hook) {
    if (memcmp(target, expect, len)) return nullptr;
    static BYTE* pool = nullptr; static int used = 0;
    if (!pool || used + 64 > 4096) { pool = AllocNear(target, 4096); used = 0; }
    if (!pool) return nullptr;
    BYTE* relay = pool + used; BYTE* tramp = relay + 16; used += 64;
    WriteAbsJmp(relay, hook);
    memcpy(tramp, target, len);
    WriteAbsJmp(tramp + len, target + len);
    DWORD old;
    VirtualProtect(target, len, PAGE_EXECUTE_READWRITE, &old);
    target[0] = 0xE9;
    *(int*)(target + 1) = (int)(relay - (target + 5));
    for (int i = 5; i < len; i++) target[i] = 0x90;
    VirtualProtect(target, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, len);
    return tramp;
}
