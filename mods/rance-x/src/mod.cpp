// RanceX4K: d3d11.dll proxy for Rance X (AliceSoft System 4, Rance10.exe, 32-bit, no ASLR).
//  - 4K rendering: the back buffer and every render target are created at screen size (the game thinks 1920x1080).
//  - Art upscaling: each 2D texture gets a one-time hi-res copy (FSR 1.0 / Lanczos / bicubic ...).
//  - Borderless: the engine's own full-screen mode is used, but its display-mode switch is blocked, so the desktop
//    resolution never changes. The engine scales the mouse by its client size itself, nothing to fake there.
// No game file is modified; deleting d3d11.dll removes the mod.
#include "common.h"
#include <d3d11_3.h>
#include <d3dcompiler.h>
#include <math.h>
#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "ctx_wrap_gen.h"
#include "shaders_gen.h"

// =============================================================================================
// Config
// =============================================================================================
static char g_iniPath[MAX_PATH];
struct Config {
    int borderless = 1;    // enter the engine's full screen at start (borderless, desktop resolution)
    int renderScale = 1;
    int artFilter = 6;     // 0 game default, 1 nearest, 2 bilinear, 3 bicubic, 4 lanczos2, 5 lanczos3, 6 FSR
    int sharpen = 25;
    int nativeText = 1;    // characters drawn by the engine at screen resolution (text.h)
    int hotkeys = 1;
    int verbose = 0;
    int osd = 1;
    int dpiAware = 1;
    int keys[6] = {};   // art filter, sharpen, compare, OSD, native text, trace (virtual-key codes)
} g_cfg;
static const char* kSec = "RanceX4K";
static int IniInt(const char* k, int d) { return GetPrivateProfileIntA(kSec, k, d, g_iniPath); }
static void IniPut(const char* k, int v) {
    char b[32]; snprintf(b, sizeof b, "%d", v);
    WritePrivateProfileStringA(kSec, k, b, g_iniPath);
}
static int ParseKey(const char* s) {
    static const struct { const char* n; int vk; } tbl[] = {{"Home", VK_HOME}, {"End", VK_END}, {"Insert", VK_INSERT}, {"Delete", VK_DELETE},
        {"Pause", VK_PAUSE}, {"ScrollLock", VK_SCROLL}, {"PageUp", VK_PRIOR}, {"PageDown", VK_NEXT}};
    while (*s == ' ') s++;
    if (!*s) return 0;
    for (auto& t : tbl) if (!_stricmp(s, t.n)) return t.vk;
    if ((s[0] == 'F' || s[0] == 'f') && s[1] >= '1' && s[1] <= '9') { int n = atoi(s + 1); if (n >= 1 && n <= 24) return VK_F1 + n - 1; }
    if (!s[1] && ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= '0' && s[0] <= '9'))) return s[0];
    if (!s[1] && s[0] >= 'a' && s[0] <= 'z') return s[0] - 32;
    int v = atoi(s);
    return v > 0 && v < 256 ? v : 0;
}
static void LoadConfig() {
    snprintf(g_iniPath, sizeof g_iniPath, "%sRanceX4K.ini", g_dir);
    if (GetFileAttributesA(g_iniPath) == INVALID_FILE_ATTRIBUTES) {
        if (FILE* f = fopen(g_iniPath, "w")) {
            fputs("; RanceX4K settings. Hotkeys in game: Home / Shift+Home = art filter, End / Shift+End = sharpening,\n"
                  "; Insert = compare with the original look, Delete = on-screen messages on/off, Pause = sharp text on/off.\n"
                  "[RanceX4K]\n"
                  "; 1 = start in borderless full screen (Alt+Enter still switches to a window and back)\n"
                  "Borderless=1\n"
                  "; 1 = draw the game at your screen resolution instead of 1920x1080\n"
                  "RenderScale=1\n"
                  "; Upscaler for art: 0 game default, 1 nearest, 2 bilinear, 3 bicubic, 4 Lanczos-2, 5 Lanczos-3, 6 FSR 1.0\n"
                  "ArtFilter=6\n"
                  "; Sharpening (RCAS) on upscaled art, 0-100 (0 = off)\n"
                  "Sharpen=25\n"
                  "; 1 = the game's text is drawn at your screen resolution; 0 = text is upscaled like the art\n"
                  "NativeText=1\n"
                  "; 1 = real screen pixels on a scaled desktop (125%, 150% ...); 0 = leave it to Windows\n"
                  "DpiAware=1\n"
                  "; 1 = show a small on-screen message when a setting changes (Delete toggles)\n"
                  "OSD=1\n"
                  "; 1 = mod hotkeys on. Keys: F1-F24, Home, End, Insert, Delete, Pause, ScrollLock, PageUp, PageDown,\n"
                  "; a letter or digit, or a virtual-key code number. (F11 is the game's, F12 the Discord mod's screenshot key.)\n"
                  "Hotkeys=1\n"
                  "KeyArtFilter=Home\n"
                  "KeySharpen=End\n"
                  "KeyCompare=Insert\n"
                  "KeyOSD=Delete\n"
                  "KeyText=Pause\n"
                  "; 1 = detailed log in RanceX4K.log (ScrollLock then logs one frame)\n"
                  "Verbose=0\n",
                  f);
            fclose(f);
        }
    }
    g_cfg.borderless = IniInt("Borderless", 1);
    g_cfg.renderScale = IniInt("RenderScale", 1);
    g_cfg.artFilter = IniInt("ArtFilter", 6);
    g_cfg.sharpen = IniInt("Sharpen", 25);
    g_cfg.nativeText = IniInt("NativeText", 1);
    g_cfg.hotkeys = IniInt("Hotkeys", 1);
    g_cfg.verbose = IniInt("Verbose", 0);
    g_cfg.osd = IniInt("OSD", 1);
    g_cfg.dpiAware = IniInt("DpiAware", 1);
    static const char* names[6] = {"KeyArtFilter", "KeySharpen", "KeyCompare", "KeyOSD", "KeyText", "KeyTrace"};
    static const char* defs[6] = {"Home", "End", "Insert", "Delete", "Pause", "ScrollLock"};
    for (int i = 0; i < 6; i++) {
        char tmp[32];
        GetPrivateProfileStringA(kSec, names[i], defs[i], tmp, sizeof tmp, g_iniPath);
        g_cfg.keys[i] = ParseKey(tmp);
        if (!g_cfg.keys[i]) g_cfg.keys[i] = ParseKey(defs[i]);
    }
    if (g_cfg.artFilter < 0 || g_cfg.artFilter > 6) g_cfg.artFilter = 6;
    if (g_cfg.sharpen < 0) g_cfg.sharpen = 0;
    if (g_cfg.sharpen > 100) g_cfg.sharpen = 100;
}
#define VLOG(...) do { if (g_cfg.verbose) Log(__VA_ARGS__); } while (0)

// =============================================================================================
// Screen geometry
// =============================================================================================
static const UINT kInternalW = 1920, kInternalH = 1080;   // the engine's stage size
static HWND g_gameWnd = nullptr;
static UINT g_logW = 0, g_logH = 0;      // back buffer size the game asked for
static UINT g_physW = 0, g_physH = 0;    // back buffer size we actually use
static float g_bbScale = 1;
static float g_S = 1;                    // render-target scale
static bool g_compare = false;
static std::atomic<int> g_artGen{1};

// =============================================================================================
// Texture tracking
// =============================================================================================
struct Shadow {
    ID3D11Texture2D* tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    UINT w = 0, h = 0, fmt = 0, mips = 1;
    void Release() {
        if (srv) srv->lpVtbl->Release(srv);
        if (rtv) rtv->lpVtbl->Release(rtv);
        if (tex) tex->lpVtbl->Release(tex);
        srv = nullptr; rtv = nullptr; tex = nullptr; w = h = fmt = 0; mips = 1;
    }
};
struct TexInfo {
    UINT64 id = 0;
    UINT w = 0, h = 0, fmt = 0, bind = 0, usage = 0, mips = 1, arr = 1;
    bool scaledRT = false;
    float fx = 1, fy = 1, ox = 0, oy = 0;
    bool isBackbuffer = false;
    bool hires = false;   // more pixels than the stage without our help (the game's own 4K back buffer)
    ID3D11ShaderResourceView* ownSrv = nullptr;
    ID3D11RenderTargetView* ownRtv = nullptr;
    UINT version = 1;
    Shadow art;
    Shadow text;      // native-resolution text (text.h), filled once when the texture is created
    UINT artVersion = 0;
    int artGen = 0;
    bool artFailed = false;
    UINT snapshotVersion = 0;
};
static std::recursive_mutex g_texMx;
static std::unordered_map<void*, std::unique_ptr<TexInfo>> g_tex;
static std::atomic<UINT64> g_nextId{1};
struct DeadTex { void* key; UINT64 id; };
static std::vector<DeadTex> g_dead;
// g_deadMx is a leaf lock: Tr_Release runs inside the D3D runtime (with its device lock held), so it must
// never wait for g_texMx, which other threads hold while calling into D3D (lock-order deadlock otherwise).
static std::mutex g_deadMx;

static const GUID kTrackerGuid = {0x2b7e4c19, 0x8d3a, 0x4f61, {0xa5, 0x0c, 0x6e, 0x91, 0x3d, 0x2f, 0x7b, 0x48}};
struct Tracker { IUnknownVtbl* lpVtbl; LONG ref; void* key; UINT64 id; };
static HRESULT STDMETHODCALLTYPE Tr_QI(IUnknown* t, REFIID riid, void** out) {
    if (IsEqualGUID(riid, IID_IUnknown)) { *out = t; t->lpVtbl->AddRef(t); return S_OK; }
    *out = nullptr;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE Tr_AddRef(IUnknown* t) { return InterlockedIncrement(&((Tracker*)t)->ref); }
static ULONG STDMETHODCALLTYPE Tr_Release(IUnknown* t) {
    Tracker* k = (Tracker*)t;
    LONG r = InterlockedDecrement(&k->ref);
    if (r == 0) {
        { std::lock_guard<std::mutex> lk(g_deadMx); g_dead.push_back({k->key, k->id}); }
        delete k;
    }
    return r;
}
static IUnknownVtbl g_trackerVtbl = {Tr_QI, Tr_AddRef, Tr_Release};
static TexInfo* FindTex(void* res) {
    auto it = g_tex.find(res);
    return it == g_tex.end() ? nullptr : it->second.get();
}
// Big hi-res copies are kept for reuse: scenes (and movies) replace stage-sized pictures all the time.
static std::vector<Shadow> g_pool;
static void PoolPut(Shadow& s) {
    if (s.tex && s.rtv && (UINT64)s.w * s.h >= 1000000) {
        if (g_pool.size() >= 6) { g_pool.front().Release(); g_pool.erase(g_pool.begin()); }
        g_pool.push_back(s);
        s = Shadow();
    } else s.Release();
}
static bool PoolGet(Shadow& s, UINT w, UINT h, UINT fmt, UINT mips) {
    for (size_t i = 0; i < g_pool.size(); i++)
        if (g_pool[i].w == w && g_pool[i].h == h && g_pool[i].fmt == fmt && g_pool[i].mips == mips) {
            s = g_pool[i];
            g_pool.erase(g_pool.begin() + i);
            return true;
        }
    return false;
}
static void FreeTexInfo(TexInfo* t) {
    PoolPut(t->art);
    t->text.Release();
    if (t->ownSrv) t->ownSrv->lpVtbl->Release(t->ownSrv);
    if (t->ownRtv) t->ownRtv->lpVtbl->Release(t->ownRtv);
    t->ownSrv = nullptr; t->ownRtv = nullptr;
}
// =============================================================================================
// D3D objects
// =============================================================================================
static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext4* g_real = nullptr;
static CtxWrap* g_wrap = nullptr;
static ID3D11DeviceContext4Vtbl g_wrapVtbl;
static ID3D11DeviceContext* g_def = nullptr;
static IDXGISwapChain* g_swap = nullptr;

static HRESULT(STDMETHODCALLTYPE* o_CreateTexture2D)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);
static HRESULT(STDMETHODCALLTYPE* o_CreateDeferred)(ID3D11Device*, UINT, ID3D11DeviceContext**);
static void(STDMETHODCALLTYPE* o_GetImmediateContext)(ID3D11Device*, ID3D11DeviceContext**);
static void(STDMETHODCALLTYPE* o_GetImmediateContext1)(ID3D11Device1*, ID3D11DeviceContext1**);
static void(STDMETHODCALLTYPE* o_GetImmediateContext2)(ID3D11Device2*, ID3D11DeviceContext2**);
static void(STDMETHODCALLTYPE* o_GetImmediateContext3)(ID3D11Device3*, ID3D11DeviceContext3**);

static ID3D11Texture2D* MakeTex(UINT w, UINT h, DXGI_FORMAT f, UINT bind, UINT mips = 1) {
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w; d.Height = h; d.MipLevels = mips; d.ArraySize = 1; d.Format = f;
    if (mips > 1) d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = bind;
    ID3D11Texture2D* t = nullptr;
    if (FAILED(o_CreateTexture2D(g_dev, &d, nullptr, &t))) return nullptr;
    return t;
}
static bool MakeShadow(Shadow& s, UINT w, UINT h, DXGI_FORMAT f, bool rt, UINT mips = 1) {
    s.Release();
    s.tex = MakeTex(w, h, f, D3D11_BIND_SHADER_RESOURCE | (rt ? D3D11_BIND_RENDER_TARGET : 0), mips);
    if (!s.tex) return false;
    if (FAILED(g_dev->lpVtbl->CreateShaderResourceView(g_dev, (ID3D11Resource*)s.tex, nullptr, &s.srv))) { s.Release(); return false; }
    if (rt && FAILED(g_dev->lpVtbl->CreateRenderTargetView(g_dev, (ID3D11Resource*)s.tex, nullptr, &s.rtv))) { s.Release(); return false; }
    s.w = w; s.h = h; s.fmt = f; s.mips = mips;
    return true;
}

// =============================================================================================
// Shaders (compiled in the background, cached on disk)
// =============================================================================================
typedef HRESULT(WINAPI* PFN_D3DCompile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
                                        ID3DBlob**, ID3DBlob**);
static PFN_D3DCompile p_D3DCompile = nullptr;
enum { SH_VS, SH_COPY, SH_ART0, SH_OSD = SH_ART0 + 12, SH_BLIT };
static const int kNumShaders = SH_BLIT + 1;
static std::vector<BYTE> g_shaderBytes[kNumShaders];
static std::atomic<bool> g_shadersReady{false};
static ID3D11VertexShader* g_vs = nullptr;
static ID3D11PixelShader* g_ps[kNumShaders] = {};
static ID3D11SamplerState* g_linear = nullptr;
static ID3D11RasterizerState* g_raster = nullptr;
static ID3D11BlendState* g_noBlend = nullptr;
static ID3D11BlendState* g_alphaBlend = nullptr;
static ID3D11DepthStencilState* g_noDepth = nullptr;
static ID3D11Buffer* g_cb = nullptr;
static int g_frame = 0;

static unsigned long long Fnv(const void* p, size_t n, unsigned long long h = 1469598103934665603ull) {
    for (size_t i = 0; i < n; i++) h = (h ^ ((const BYTE*)p)[i]) * 1099511628211ull;
    return h;
}
static bool CompileOne(int idx, std::vector<BYTE>& out) {
    const char* entry = idx == SH_VS ? "VS_MAIN" : idx == SH_COPY ? "PS_COPY" : idx == SH_OSD ? "PS_OSD" : idx == SH_BLIT ? "PS_BLIT" : "PS_ART";
    const char* prof = idx == SH_VS ? "vs_5_0" : "ps_5_0";
    char art[8] = "0", sh[8] = "0";
    D3D_SHADER_MACRO defs[3] = {};
    if (idx >= SH_ART0 && idx < SH_OSD) {
        snprintf(art, sizeof art, "%d", (idx - SH_ART0) / 2 + 1);
        snprintf(sh, sizeof sh, "%d", (idx - SH_ART0) % 2);
        defs[0] = {"ART", art};
        defs[1] = {"SHARPEN", sh};
    }
    ID3DBlob *code = nullptr, *err = nullptr;
    HRESULT hr = p_D3DCompile(kShaderSource, strlen(kShaderSource), "shaders.hlsl", defs, nullptr, entry, prof,
                              D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        Log("shader %d compile failed: %s", idx, err ? (char*)err->lpVtbl->GetBufferPointer(err) : "?");
        if (err) err->lpVtbl->Release(err);
        return false;
    }
    if (err) err->lpVtbl->Release(err);
    out.assign((BYTE*)code->lpVtbl->GetBufferPointer(code), (BYTE*)code->lpVtbl->GetBufferPointer(code) + code->lpVtbl->GetBufferSize(code));
    code->lpVtbl->Release(code);
    return true;
}
static DWORD WINAPI ShaderThread(LPVOID) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%sRanceX4K_shaders.cache", g_dir);
    unsigned long long hash = Fnv(kShaderSource, strlen(kShaderSource), kNumShaders);
    bool loaded = false;
    if (FILE* f = fopen(path, "rb")) {
        unsigned long long h = 0;
        if (fread(&h, 8, 1, f) == 1 && h == hash) {
            loaded = true;
            for (int i = 0; i < kNumShaders && loaded; i++) {
                UINT n = 0;
                if (fread(&n, 4, 1, f) != 1 || n > (1 << 20)) { loaded = false; break; }
                g_shaderBytes[i].resize(n);
                if (n && fread(g_shaderBytes[i].data(), 1, n, f) != n) loaded = false;
            }
        }
        fclose(f);
    }
    if (!loaded) {
        HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
        p_D3DCompile = m ? (PFN_D3DCompile)GetProcAddress(m, "D3DCompile") : nullptr;
        if (!p_D3DCompile) { Log("d3dcompiler_47.dll not found: art upscaling disabled"); return 0; }
        DWORD t0 = GetTickCount();
        for (int i = 0; i < kNumShaders; i++)
            if (!CompileOne(i, g_shaderBytes[i])) return 0;
        Log("compiled %d shaders in %lu ms", kNumShaders, GetTickCount() - t0);
        if (FILE* f = fopen(path, "wb")) {
            fwrite(&hash, 8, 1, f);
            for (int i = 0; i < kNumShaders; i++) {
                UINT n = (UINT)g_shaderBytes[i].size();
                fwrite(&n, 4, 1, f);
                fwrite(g_shaderBytes[i].data(), 1, n, f);
            }
            fclose(f);
        }
    }
    g_shadersReady = true;
    return 0;
}
static bool g_gpuReady = false, g_gpuFailed = false;
static bool CreateGpuObjects();
static bool EnsureGpuObjects() {
    if (g_gpuReady) return true;
    if (!g_shadersReady || g_gpuFailed) return false;
    g_gpuReady = CreateGpuObjects();
    g_gpuFailed = !g_gpuReady;
    Log("GPU objects ready: %d", g_gpuReady);
    return g_gpuReady;
}
static bool CreateGpuObjects() {
    if (FAILED(g_dev->lpVtbl->CreateVertexShader(g_dev, g_shaderBytes[SH_VS].data(), g_shaderBytes[SH_VS].size(), nullptr, &g_vs))) return false;
    for (int i = SH_COPY; i < kNumShaders; i++)
        if (FAILED(g_dev->lpVtbl->CreatePixelShader(g_dev, g_shaderBytes[i].data(), g_shaderBytes[i].size(), nullptr, &g_ps[i]))) return false;
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    g_dev->lpVtbl->CreateSamplerState(g_dev, &sd, &g_linear);
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    g_dev->lpVtbl->CreateRasterizerState(g_dev, &rd, &g_raster);
    D3D11_BLEND_DESC bd = {};
    bd.RenderTarget[0].RenderTargetWriteMask = 0xF;
    g_dev->lpVtbl->CreateBlendState(g_dev, &bd, &g_noBlend);
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    g_dev->lpVtbl->CreateBlendState(g_dev, &bd, &g_alphaBlend);
    D3D11_DEPTH_STENCIL_DESC dd = {};
    g_dev->lpVtbl->CreateDepthStencilState(g_dev, &dd, &g_noDepth);
    D3D11_BUFFER_DESC cbd = {};
    cbd.ByteWidth = 64; cbd.Usage = D3D11_USAGE_DEFAULT; cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    g_dev->lpVtbl->CreateBuffer(g_dev, &cbd, nullptr, &g_cb);
    if (FAILED(o_CreateDeferred(g_dev, 0, &g_def))) { Log("CreateDeferredContext failed"); return false; }
    return g_linear && g_raster && g_noBlend && g_alphaBlend && g_noDepth && g_cb;
}
// One full-viewport pass on a deferred context, executed with the immediate context's state restored.
static void RunPass(ID3D11ShaderResourceView* src, float srcW, float srcH, const float uv[4], ID3D11RenderTargetView* dst,
                    const D3D11_VIEWPORT& vp, int ps, float fade = -1) {
    ID3D11DeviceContext* d = g_def;
    float cb[16] = {srcW, srcH, 1.0f / srcW, 1.0f / srcH, uv[0], uv[1], uv[2], uv[3],
                    exp2f(-2.0f * (1.0f - g_cfg.sharpen / 100.0f)), fade, 0, 0,
                    1.0f / vp.Width, 1.0f / vp.Height, vp.Width, vp.Height};
    d->lpVtbl->UpdateSubresource(d, (ID3D11Resource*)g_cb, 0, nullptr, cb, 0, 0);
    d->lpVtbl->IASetPrimitiveTopology(d, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    d->lpVtbl->IASetInputLayout(d, nullptr);
    d->lpVtbl->VSSetShader(d, g_vs, nullptr, 0);
    d->lpVtbl->VSSetConstantBuffers(d, 0, 1, &g_cb);
    d->lpVtbl->PSSetShader(d, g_ps[ps], nullptr, 0);
    d->lpVtbl->PSSetConstantBuffers(d, 0, 1, &g_cb);
    d->lpVtbl->PSSetShaderResources(d, 0, 1, &src);
    d->lpVtbl->PSSetSamplers(d, 0, 1, &g_linear);
    d->lpVtbl->RSSetState(d, g_raster);
    d->lpVtbl->RSSetViewports(d, 1, &vp);
    float bf[4] = {};
    d->lpVtbl->OMSetBlendState(d, fade >= 0 ? g_alphaBlend : g_noBlend, bf, 0xFFFFFFFF);
    d->lpVtbl->OMSetDepthStencilState(d, g_noDepth, 0);
    d->lpVtbl->OMSetRenderTargets(d, 1, &dst, nullptr);
    d->lpVtbl->Draw(d, 3, 0);
    ID3D11CommandList* cl = nullptr;
    if (SUCCEEDED(d->lpVtbl->FinishCommandList(d, FALSE, &cl)) && cl) {
        g_real->lpVtbl->ExecuteCommandList(g_real, cl, TRUE);
        cl->lpVtbl->Release(cl);
    }
}

// =============================================================================================
// Art shadows
// =============================================================================================
static int g_artBudget = 0;
static int g_statArt = 0;
static bool ArtEligible(TexInfo* t) {
    if (t->scaledRT || t->artFailed) return false;
    if (t->bind & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_UNORDERED_ACCESS)) return false;
    if (!(t->bind & D3D11_BIND_SHADER_RESOURCE)) return false;
    if (t->arr != 1) return false;
    if (t->fmt != DXGI_FORMAT_R8G8B8A8_UNORM && t->fmt != DXGI_FORMAT_B8G8R8A8_UNORM && t->fmt != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB &&
        t->fmt != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB && t->fmt != DXGI_FORMAT_B8G8R8X8_UNORM)
        return false;
    if (t->w < 8 || t->h < 8) return false;
    return true;
}
static ID3D11ShaderResourceView* ArtShadowFor(TexInfo* t, ID3D11ShaderResourceView* srv) {
    if (g_cfg.artFilter == 0 || !ArtEligible(t)) return srv;
    int gen = g_artGen;
    if (t->art.srv && t->snapshotVersion == t->version) return t->art.srv;
    if (t->art.srv && t->artVersion == t->version && t->artGen == gen) return t->art.srv;
    if (!EnsureGpuObjects() || g_artBudget <= 0) return t->art.srv && t->artVersion == t->version ? t->art.srv : srv;
    float sc = g_S;
    UINT maxDim = t->w > t->h ? t->w : t->h;
    if (maxDim * sc > 8192) sc = 8192.0f / maxDim;
    if ((double)t->w * t->h * sc * sc > 24e6) sc = (float)sqrt(24e6 / ((double)t->w * t->h));
    if (sc < 1.2f) { t->artFailed = true; return srv; }
    UINT pw = (UINT)lroundf(t->w * sc), ph = (UINT)lroundf(t->h * sc);
    if (!t->art.tex || t->art.w != pw || t->art.h != ph) {
        UINT mips = 1;   // sprites the game draws shrunk come with mipmaps: give the copy its own chain
        if (t->mips > 1) for (UINT m = pw > ph ? pw : ph; m > 1 && mips < t->mips + 1; m >>= 1) mips++;
        PoolPut(t->art);
        if (!PoolGet(t->art, pw, ph, t->fmt, mips) && !MakeShadow(t->art, pw, ph, (DXGI_FORMAT)t->fmt, true, mips)) { t->artFailed = true; Log("art shadow alloc failed %ux%u", pw, ph); return srv; }
    }
    int ps = SH_ART0 + (g_cfg.artFilter - 1) * 2 + (g_cfg.sharpen > 0 ? 1 : 0);
    float uv[4] = {0, 0, 1, 1};
    D3D11_VIEWPORT vp = {0, 0, (float)pw, (float)ph, 0, 1};
    RunPass(srv, (float)t->w, (float)t->h, uv, t->art.rtv, vp, ps);
    if (t->art.mips > 1) g_real->lpVtbl->GenerateMips(g_real, t->art.srv);
    t->artVersion = t->version;
    t->artGen = gen;
    g_artBudget--;
    g_statArt++;
    return t->art.srv;
}

// =============================================================================================
// Frame trace (Pause, Verbose=1)
// =============================================================================================
static bool g_trace = false;
static std::string DescView(void* view) {
    if (!view) return "-";
    ID3D11Resource* r = nullptr;
    ((ID3D11View*)view)->lpVtbl->GetResource((ID3D11View*)view, &r);
    if (r) r->lpVtbl->Release(r);
    char b[160];
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    TexInfo* t = FindTex(r);
    if (!t) {
        for (auto& kv : g_tex) {
            if (kv.second->text.tex == (void*)r) { snprintf(b, sizeof b, "TEXT(%ux%u)", kv.second->w, kv.second->h); return b; }
            if (kv.second->art.tex == (void*)r) { snprintf(b, sizeof b, "ART(%ux%u)", kv.second->w, kv.second->h); return b; }
        }
        snprintf(b, sizeof b, "?%p", r);
        return b;
    }
    snprintf(b, sizeof b, "%ux%u%s%s m%u#%llu", t->w, t->h, t->scaledRT ? "*S" : "", t->isBackbuffer ? "BB" : "", t->mips,
             (unsigned long long)t->id);
    return b;
}
static void o_TexDescRaw(ID3D11Texture2D* t, D3D11_TEXTURE2D_DESC* d);
static void DumpTexture(ID3D11Resource* r, const char* name) {
    D3D11_TEXTURE2D_DESC d;
    o_TexDescRaw((ID3D11Texture2D*)r, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ID3D11Texture2D* st = nullptr;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(o_CreateTexture2D(g_dev, &d, nullptr, &st))) return;
    g_real->lpVtbl->CopyResource(g_real, (ID3D11Resource*)st, r);
    if (SUCCEEDED(g_real->lpVtbl->Map(g_real, (ID3D11Resource*)st, 0, D3D11_MAP_READ, 0, &m))) {
        char fn[MAX_PATH];
        snprintf(fn, sizeof fn, "%sRanceX4K_%s_%ux%u.raw", g_dir, name, d.Width, d.Height);
        if (FILE* f = fopen(fn, "wb")) { for (UINT y = 0; y < d.Height; y++) fwrite((BYTE*)m.pData + (size_t)y * m.RowPitch, 4, d.Width, f); fclose(f); }
        g_real->lpVtbl->Unmap(g_real, (ID3D11Resource*)st, 0);
    }
    st->lpVtbl->Release(st);
}
static void DumpBound(ID3D11ShaderResourceView* v, int idx, UINT start, UINT n) {   // Verbose=2: the texture, sampler and vertices of a traced draw
    ID3D11Resource* r = nullptr;
    v->lpVtbl->GetResource(v, &r);
    D3D11_TEXTURE2D_DESC d;
    ((ID3D11Texture2D*)r)->lpVtbl->GetDesc((ID3D11Texture2D*)r, &d);
    if (n == 4 || (d.Width <= 1024 && d.Height <= 1024)) {
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
        ID3D11Texture2D* st = nullptr;
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(o_CreateTexture2D(g_dev, &d, nullptr, &st))) {
            g_real->lpVtbl->CopyResource(g_real, (ID3D11Resource*)st, r);
            if (SUCCEEDED(g_real->lpVtbl->Map(g_real, (ID3D11Resource*)st, 0, D3D11_MAP_READ, 0, &m))) {
                if (d.Width <= 1024) {
                char fn[MAX_PATH];
                snprintf(fn, sizeof fn, "%sRanceX4K_bound_%02d_%ux%u.raw", g_dir, idx, d.Width, d.Height);
                if (FILE* f = fopen(fn, "wb")) { for (UINT y = 0; y < d.Height; y++) fwrite((BYTE*)m.pData + (size_t)y * m.RowPitch, 4, d.Width, f); fclose(f); }
                }
                g_real->lpVtbl->Unmap(g_real, (ID3D11Resource*)st, 0);
            }
            st->lpVtbl->Release(st);
        }
        ID3D11SamplerState* ss = nullptr;
        g_real->lpVtbl->PSGetSamplers(g_real, 0, 1, &ss);
        if (ss) { D3D11_SAMPLER_DESC sd; ss->lpVtbl->GetDesc(ss, &sd); Log("    sampler filter 0x%x address %d bias %.2f", sd.Filter, sd.AddressU, sd.MipLODBias); ss->lpVtbl->Release(ss); }
        ID3D11Buffer* vb = nullptr; UINT stride = 0, off = 0;
        g_real->lpVtbl->IAGetVertexBuffers(g_real, 0, 1, &vb, &stride, &off);
        if (vb) {
            D3D11_BUFFER_DESC bd; vb->lpVtbl->GetDesc(vb, &bd);
            bd.Usage = D3D11_USAGE_STAGING; bd.BindFlags = 0; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; bd.MiscFlags = 0;
            ID3D11Buffer* sb = nullptr;
            if (SUCCEEDED(g_dev->lpVtbl->CreateBuffer(g_dev, &bd, nullptr, &sb))) {
                g_real->lpVtbl->CopyResource(g_real, (ID3D11Resource*)sb, (ID3D11Resource*)vb);
                if (SUCCEEDED(g_real->lpVtbl->Map(g_real, (ID3D11Resource*)sb, 0, D3D11_MAP_READ, 0, &m))) {
                    for (UINT i = start; i < start + n && off + (i + 1) * stride <= bd.ByteWidth; i++) {
                        const float* q = (const float*)((BYTE*)m.pData + off + i * stride);
                        Log("    v%u stride %u: %.4f %.4f %.4f %.4f %.5f %.7f %.7f", i, stride, q[0], q[1], q[2], q[3], q[4], q[5], stride >= 28 ? q[6] : 0.f);
                    }
                    g_real->lpVtbl->Unmap(g_real, (ID3D11Resource*)sb, 0);
                }
                sb->lpVtbl->Release(sb);
            }
            vb->lpVtbl->Release(vb);
        }
    }
    r->lpVtbl->Release(r);
}
static void DumpCrop(ID3D11RenderTargetView* rt, int idx) {   // the "Start" button area of the target, before this draw
    ID3D11Resource* r = nullptr;
    rt->lpVtbl->GetResource(rt, &r);
    D3D11_TEXTURE2D_DESC d;
    ((ID3D11Texture2D*)r)->lpVtbl->GetDesc((ID3D11Texture2D*)r, &d);
    o_TexDescRaw((ID3D11Texture2D*)r, &d);
    D3D11_BLEND_DESC bd = {}; ID3D11BlendState* bs = nullptr; float bf[4]; UINT sm;
    g_real->lpVtbl->OMGetBlendState(g_real, &bs, bf, &sm);
    if (bs) { bs->lpVtbl->GetDesc(bs, &bd); bs->lpVtbl->Release(bs); }
    Log("    target really %ux%u samples %u format %u; blend %d src %d dst %d op %d a2c %d", d.Width, d.Height, d.SampleDesc.Count, d.Format,
        bd.RenderTarget[0].BlendEnable, bd.RenderTarget[0].SrcBlend, bd.RenderTarget[0].DestBlend, bd.RenderTarget[0].BlendOp, bd.AlphaToCoverageEnable);
    if (d.Width >= 3840 && d.SampleDesc.Count == 1) {
        D3D11_BOX b = {1640, 1590, 0, 1800, 1680, 1};
        d.Width = 160; d.Height = 90; d.MipLevels = 1; d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
        ID3D11Texture2D* st = nullptr;
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(o_CreateTexture2D(g_dev, &d, nullptr, &st))) {
            g_real->lpVtbl->CopySubresourceRegion(g_real, (ID3D11Resource*)st, 0, 0, 0, 0, r, 0, &b);
            if (SUCCEEDED(g_real->lpVtbl->Map(g_real, (ID3D11Resource*)st, 0, D3D11_MAP_READ, 0, &m))) {
                char fn[MAX_PATH];
                snprintf(fn, sizeof fn, "%sRanceX4K_crop_%02d_160x90.raw", g_dir, idx);
                if (FILE* f = fopen(fn, "wb")) { for (UINT y = 0; y < 90; y++) fwrite((BYTE*)m.pData + (size_t)y * m.RowPitch, 4, 160, f); fclose(f); }
                g_real->lpVtbl->Unmap(g_real, (ID3D11Resource*)st, 0);
            }
            st->lpVtbl->Release(st);
        }
    }
    r->lpVtbl->Release(r);
}
static void TraceDraw(const char* what, UINT n, UINT start = 0) {
    if (!g_trace) return;
    static int idx = 0;
    static int fr = -1;
    if (fr != g_frame) { fr = g_frame; idx = 0; }
    ID3D11RenderTargetView* rt = nullptr;
    ID3D11DepthStencilView* ds = nullptr;
    g_real->lpVtbl->OMGetRenderTargets(g_real, 1, &rt, &ds);
    ID3D11ShaderResourceView* srv[3] = {};
    g_real->lpVtbl->PSGetShaderResources(g_real, 0, 3, srv);
    D3D11_VIEWPORT vp = {}; UINT nvp = 1;
    g_real->lpVtbl->RSGetViewports(g_real, &nvp, &vp);
    Log("  %s %u rt=%s vp=%.0f,%.0f %.0fx%.0f t0=%s t1=%s t2=%s", what, n, DescView(rt).c_str(), vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height,
        DescView(srv[0]).c_str(), DescView(srv[1]).c_str(), DescView(srv[2]).c_str());
    if (g_cfg.verbose >= 2 && srv[0]) DumpBound(srv[0], idx, start, n);
    if (g_cfg.verbose >= 2 && rt) DumpCrop(rt, idx);
    idx++;
    if (rt) rt->lpVtbl->Release(rt);
    if (ds) ds->lpVtbl->Release(ds);
    for (auto v : srv) if (v) v->lpVtbl->Release(v);
}

// =============================================================================================
// Context wrapper overrides
// =============================================================================================
static float g_curFx = 1, g_curFy = 1, g_curOx = 0, g_curOy = 0;
static bool g_curScaled = false;
static D3D11_VIEWPORT g_logVp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
static UINT g_logVpN = 0;
static D3D11_RECT g_logSc[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
static UINT g_logScN = 0;
static ID3D11ShaderResourceView* g_logSrv[16] = {};
static bool g_bbClearedThisFrame = false;

// The device context only holds the substitute, so keep the game's own view alive while it counts as bound.
static void SetLogSrv(UINT i, ID3D11ShaderResourceView* v) {
    if (v) v->lpVtbl->AddRef(v);
    if (g_logSrv[i]) g_logSrv[i]->lpVtbl->Release(g_logSrv[i]);
    g_logSrv[i] = v;
}
static void* ViewResource(void* view) {
    if (!view) return nullptr;
    ID3D11Resource* r = nullptr;
    ((ID3D11View*)view)->lpVtbl->GetResource((ID3D11View*)view, &r);
    if (r) r->lpVtbl->Release(r);
    return r;
}
static void ApplyViewports() {
    if (!g_logVpN) return;
    D3D11_VIEWPORT v[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    for (UINT i = 0; i < g_logVpN; i++) {
        v[i] = g_logVp[i];
        v[i].TopLeftX = g_logVp[i].TopLeftX * g_curFx + g_curOx;
        v[i].TopLeftY = g_logVp[i].TopLeftY * g_curFy + g_curOy;
        v[i].Width = g_logVp[i].Width * g_curFx;
        v[i].Height = g_logVp[i].Height * g_curFy;
    }
    g_real->lpVtbl->RSSetViewports(g_real, g_logVpN, v);
}
static void ApplyScissors() {
    if (!g_logScN) return;
    D3D11_RECT r[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    for (UINT i = 0; i < g_logScN; i++) {
        r[i].left = (LONG)floorf(g_logSc[i].left * g_curFx + g_curOx);
        r[i].top = (LONG)floorf(g_logSc[i].top * g_curFy + g_curOy);
        r[i].right = (LONG)ceilf(g_logSc[i].right * g_curFx + g_curOx);
        r[i].bottom = (LONG)ceilf(g_logSc[i].bottom * g_curFy + g_curOy);
    }
    g_real->lpVtbl->RSSetScissorRects(g_real, g_logScN, r);
}
static ID3D11ShaderResourceView* Substitute(ID3D11ShaderResourceView* srv) {
    if (!srv || g_compare) return srv;
    void* res = ViewResource(srv);
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    TexInfo* t = FindTex(res);
    if (!t) return srv;
    if (!g_curScaled) return srv;
    if (g_cfg.nativeText && t->text.srv && t->version == 1) return t->text.srv;
    return ArtShadowFor(t, srv);
}
static void STDMETHODCALLTYPE W_PSSetShaderResources(ID3D11DeviceContext4* This, UINT start, UINT n, ID3D11ShaderResourceView* const* v) {
    ID3D11ShaderResourceView* out[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];
    if (n > D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT) n = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
    for (UINT i = 0; i < n; i++) {
        out[i] = v ? v[i] : nullptr;
        if (start + i < 16) SetLogSrv(start + i, out[i]);
        out[i] = Substitute(out[i]);
    }
    g_real->lpVtbl->PSSetShaderResources(g_real, start, n, out);
}
static void ReapplySrvs() {
    ID3D11ShaderResourceView* out[16];
    int last = -1;
    for (int i = 0; i < 16; i++) {
        out[i] = Substitute(g_logSrv[i]);
        if (g_logSrv[i]) last = i;
    }
    if (last >= 0) g_real->lpVtbl->PSSetShaderResources(g_real, 0, last + 1, out);
}
static void OnRenderTargetChange(ID3D11RenderTargetView* rt0) {
    float fx = 1, fy = 1, ox = 0, oy = 0;
    bool scaled = false, bb = false;
    if (rt0) {
        void* res = ViewResource(rt0);
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        if (TexInfo* t = FindTex(res)) {
            if (t->scaledRT) { fx = t->fx; fy = t->fy; ox = t->ox; oy = t->oy; scaled = true; }
            if (t->hires) scaled = true;
            bb = t->isBackbuffer;
        }
    }
    bool changed = fx != g_curFx || fy != g_curFy || ox != g_curOx || oy != g_curOy;
    bool scaledChanged = scaled != g_curScaled;
    g_curFx = fx; g_curFy = fy; g_curOx = ox; g_curOy = oy; g_curScaled = scaled;
    if (bb && rt0 && !g_bbClearedThisFrame && (ox > 0.5f || oy > 0.5f)) {
        float black[4] = {0, 0, 0, 1};
        g_real->lpVtbl->ClearRenderTargetView(g_real, rt0, black);
    }
    if (bb) g_bbClearedThisFrame = true;
    if (changed) { ApplyViewports(); ApplyScissors(); }
    if (scaledChanged) ReapplySrvs();
}
static void STDMETHODCALLTYPE W_OMSetRenderTargets(ID3D11DeviceContext4* This, UINT n, ID3D11RenderTargetView* const* rtv, ID3D11DepthStencilView* dsv) {
    g_real->lpVtbl->OMSetRenderTargets(g_real, n, rtv, dsv);
    OnRenderTargetChange(n && rtv ? rtv[0] : nullptr);
}
static void STDMETHODCALLTYPE W_OMSetRenderTargetsAndUAVs(ID3D11DeviceContext4* This, UINT n, ID3D11RenderTargetView* const* rtv, ID3D11DepthStencilView* dsv,
                                                           UINT uavStart, UINT nUav, ID3D11UnorderedAccessView* const* uav, const UINT* counts) {
    g_real->lpVtbl->OMSetRenderTargetsAndUnorderedAccessViews(g_real, n, rtv, dsv, uavStart, nUav, uav, counts);
    if (n != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL) OnRenderTargetChange(n && rtv ? rtv[0] : nullptr);
}
static void STDMETHODCALLTYPE W_RSSetViewports(ID3D11DeviceContext4* This, UINT n, const D3D11_VIEWPORT* v) {
    if (n > D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE) n = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    g_logVpN = n;
    for (UINT i = 0; i < n; i++) g_logVp[i] = v[i];
    if (g_curFx == 1 && g_curFy == 1 && g_curOx == 0 && g_curOy == 0) g_real->lpVtbl->RSSetViewports(g_real, n, v);
    else ApplyViewports();
}
static void STDMETHODCALLTYPE W_RSSetScissorRects(ID3D11DeviceContext4* This, UINT n, const D3D11_RECT* r) {
    if (n > D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE) n = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    g_logScN = n;
    for (UINT i = 0; i < n; i++) g_logSc[i] = r[i];
    if (g_curFx == 1 && g_curFy == 1 && g_curOx == 0 && g_curOy == 0) g_real->lpVtbl->RSSetScissorRects(g_real, n, r);
    else ApplyScissors();
}
static void STDMETHODCALLTYPE W_RSGetViewports(ID3D11DeviceContext4* This, UINT* n, D3D11_VIEWPORT* v) {
    if (!n) return;
    if (!v) { *n = g_logVpN; return; }
    UINT k = *n < g_logVpN ? *n : g_logVpN;
    for (UINT i = 0; i < k; i++) v[i] = g_logVp[i];
    for (UINT i = k; i < *n; i++) v[i] = D3D11_VIEWPORT{};
    *n = g_logVpN;
}
static void STDMETHODCALLTYPE W_RSGetScissorRects(ID3D11DeviceContext4* This, UINT* n, D3D11_RECT* r) {
    if (!n) return;
    if (!r) { *n = g_logScN; return; }
    UINT k = *n < g_logScN ? *n : g_logScN;
    for (UINT i = 0; i < k; i++) r[i] = g_logSc[i];
    for (UINT i = k; i < *n; i++) r[i] = D3D11_RECT{};
    *n = g_logScN;
}
static void STDMETHODCALLTYPE W_PSGetShaderResources(ID3D11DeviceContext4* This, UINT start, UINT n, ID3D11ShaderResourceView** v) {
    g_real->lpVtbl->PSGetShaderResources(g_real, start, n, v);
    for (UINT i = 0; i < n && v; i++)
        if (start + i < 16 && v[i] && v[i] != g_logSrv[start + i] && g_logSrv[start + i]) {
            v[i]->lpVtbl->Release(v[i]);
            v[i] = g_logSrv[start + i];
            v[i]->lpVtbl->AddRef(v[i]);
        }
}
// --- pixel shaders that need help on an enlarged surface
// PS_SCALER: the game's own enlarging shader for the last step to the screen.
// PS_CLIP: shaders that cut to "ClipAreaRect", given in 1080p pixels, by the pixel's position on the surface.
//          Their settings (MulColor, AddColor, ClipAreaRect, AlphaClipperSize; 64 bytes) are enlarged for the draw.
enum { PS_SCALER = 1, PS_CLIP = 2 };
struct SpecialPs { ID3D11PixelShader* ps; int kind; };
static std::vector<SpecialPs> g_specialPs;      // held by a reference each, so the pointers stay unique
static ID3D11PixelShader* g_logPs = nullptr;    // compared only
static int g_logPsKind = 0;
struct PsConst { ID3D11Buffer* buf; bool ok, known; const void* map; float v[16]; };   // the game's settings buffers
static std::vector<PsConst> g_psConst;
static ID3D11Buffer* g_logPsCb = nullptr;       // compared only
static ID3D11Buffer* g_clipCb = nullptr;
static int g_statClip = 0;

static PsConst* FindPsConst(void* b) {
    for (auto& c : g_psConst) if ((void*)c.buf == b) return &c;
    return nullptr;
}
static void PsConstData(void* b, const void* data) {
    if (g_psConst.empty() || !data) return;
    PsConst* c = FindPsConst(b);
    if (c && c->ok) { memcpy(c->v, data, 64); c->known = true; }
}
static void STDMETHODCALLTYPE W_PSSetConstantBuffers(ID3D11DeviceContext4* This, UINT start, UINT n, ID3D11Buffer* const* b) {
    if (start == 0 && n) {
        g_logPsCb = b ? b[0] : nullptr;
        if (g_logPsCb && !FindPsConst(g_logPsCb)) {
            D3D11_BUFFER_DESC d;
            g_logPsCb->lpVtbl->GetDesc(g_logPsCb, &d);
            g_logPsCb->lpVtbl->AddRef(g_logPsCb);
            g_psConst.push_back({g_logPsCb, d.ByteWidth == 64, false, nullptr, {}});
        }
    }
    g_real->lpVtbl->PSSetConstantBuffers(g_real, start, n, b);
}
static void STDMETHODCALLTYPE W_PSSetShader(ID3D11DeviceContext4* This, ID3D11PixelShader* ps, ID3D11ClassInstance* const* ci, UINT n) {
    g_logPs = ps;
    g_logPsKind = 0;
    for (auto& s : g_specialPs) if (s.ps == ps) g_logPsKind = s.kind;
    g_real->lpVtbl->PSSetShader(g_real, ps, ci, n);
}
static bool ReadBack(PsConst* c) {   // written before we first saw it
    D3D11_BUFFER_DESC d = {64, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
    ID3D11Buffer* st = nullptr;
    if (FAILED(g_dev->lpVtbl->CreateBuffer(g_dev, &d, nullptr, &st))) return false;
    g_real->lpVtbl->CopyResource(g_real, (ID3D11Resource*)st, (ID3D11Resource*)c->buf);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_real->lpVtbl->Map(g_real, (ID3D11Resource*)st, 0, D3D11_MAP_READ, 0, &m))) {
        memcpy(c->v, m.pData, 64);
        c->known = true;
        g_real->lpVtbl->Unmap(g_real, (ID3D11Resource*)st, 0);
    }
    st->lpVtbl->Release(st);
    return c->known;
}
static bool BindClip() {   // true: our copy is bound and has to be taken off again
    if (!g_logPsCb || (g_curFx == 1 && g_curFy == 1 && g_curOx == 0 && g_curOy == 0)) return false;
    PsConst* c = FindPsConst(g_logPsCb);
    if (!c || !c->ok || (!c->known && !ReadBack(c))) return false;
    float v[16];
    memcpy(v, c->v, 64);
    v[8] = v[8] * g_curFx + g_curOx; v[9] = v[9] * g_curFy + g_curOy;       // left, top
    v[10] = v[10] * g_curFx + g_curOx; v[11] = v[11] * g_curFy + g_curOy;   // right, bottom
    v[12] /= g_curFx; v[13] /= g_curFy;                                     // 1 / size of the mask picture
    v[14] = v[14] * g_curFx + g_curOx; v[15] = v[15] * g_curFy + g_curOy;   // its place
    if (!g_clipCb) {
        D3D11_BUFFER_DESC d = {64, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
        if (FAILED(g_dev->lpVtbl->CreateBuffer(g_dev, &d, nullptr, &g_clipCb))) return false;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(g_real->lpVtbl->Map(g_real, (ID3D11Resource*)g_clipCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
    memcpy(m.pData, v, 64);
    g_real->lpVtbl->Unmap(g_real, (ID3D11Resource*)g_clipCb, 0);
    if (g_trace) Log("    clip %.1f,%.1f - %.1f,%.1f mask %.6f %.6f at %.1f,%.1f", c->v[8], c->v[9], c->v[10], c->v[11], c->v[12], c->v[13], c->v[14], c->v[15]);
    g_real->lpVtbl->PSSetConstantBuffers(g_real, 0, 1, &g_clipCb);
    g_statClip++;
    return true;
}
static void STDMETHODCALLTYPE W_DrawIndexed(ID3D11DeviceContext4* This, UINT n, UINT s, INT b) {
    TraceDraw("DrawIndexed", n);
    bool clip = g_logPsKind == PS_CLIP && BindClip();
    g_real->lpVtbl->DrawIndexed(g_real, n, s, b);
    if (clip) g_real->lpVtbl->PSSetConstantBuffers(g_real, 0, 1, &g_logPsCb);
}
static void STDMETHODCALLTYPE W_Draw(ID3D11DeviceContext4* This, UINT n, UINT s) {
    TraceDraw("Draw", n, s);
    bool swap = false;
    if (g_logPsKind == PS_SCALER && !g_compare && g_logSrv[0]) {
        void* res = ViewResource(g_logSrv[0]);
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        TexInfo* t = FindTex(res);
        swap = t && t->scaledRT;
    }
    if (!swap || !EnsureGpuObjects()) {
        bool clip = g_logPsKind == PS_CLIP && BindClip();
        g_real->lpVtbl->Draw(g_real, n, s);
        if (clip) g_real->lpVtbl->PSSetConstantBuffers(g_real, 0, 1, &g_logPsCb);
        return;
    }
    ID3D11SamplerState* old = nullptr;
    g_real->lpVtbl->PSGetSamplers(g_real, 0, 1, &old);
    g_real->lpVtbl->PSSetSamplers(g_real, 0, 1, &g_linear);
    g_real->lpVtbl->PSSetShader(g_real, g_ps[SH_BLIT], nullptr, 0);
    g_real->lpVtbl->Draw(g_real, n, s);
    g_real->lpVtbl->PSSetShader(g_real, g_logPs, nullptr, 0);
    g_real->lpVtbl->PSSetSamplers(g_real, 0, 1, &old);
    if (old) old->lpVtbl->Release(old);
}

static void Touch(void* res) {
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    if (TexInfo* t = FindTex(res)) t->version++;
}
static void STDMETHODCALLTYPE W_UpdateSubresource(ID3D11DeviceContext4* This, ID3D11Resource* r, UINT sub, const D3D11_BOX* box, const void* data, UINT rp, UINT dp) {
    g_real->lpVtbl->UpdateSubresource(g_real, r, sub, box, data, rp, dp);
    if (!box) PsConstData(r, data);
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    TexInfo* t = FindTex(r);
    if (!t) return;
    t->version++;
}
static void STDMETHODCALLTYPE W_UpdateSubresource1(ID3D11DeviceContext4* This, ID3D11Resource* r, UINT sub, const D3D11_BOX* box, const void* data, UINT rp,
                                                    UINT dp, UINT flags) {
    g_real->lpVtbl->UpdateSubresource1(g_real, r, sub, box, data, rp, dp, flags);
    if (!box) PsConstData(r, data);
    Touch(r);
}
static HRESULT STDMETHODCALLTYPE W_Map(ID3D11DeviceContext4* This, ID3D11Resource* r, UINT sub, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE* m) {
    HRESULT hr = g_real->lpVtbl->Map(g_real, r, sub, type, flags, m);
    if (SUCCEEDED(hr) && type != D3D11_MAP_READ) {
        if (!g_psConst.empty()) if (PsConst* c = FindPsConst(r)) c->map = m->pData;
        Touch(r);
    }
    return hr;
}
static void STDMETHODCALLTYPE W_Unmap(ID3D11DeviceContext4* This, ID3D11Resource* r, UINT sub) {
    if (!g_psConst.empty()) if (PsConst* c = FindPsConst(r)) { PsConstData(r, c->map); c->map = nullptr; }
    g_real->lpVtbl->Unmap(g_real, r, sub);
    Touch(r);
}

// --- copies between scaled and unscaled textures
static std::unordered_map<UINT64, Shadow> g_tempRT;
static Shadow* TempRT(UINT w, UINT h, UINT fmt) {
    UINT64 k = ((UINT64)w << 40) | ((UINT64)h << 16) | fmt;
    Shadow& s = g_tempRT[k];
    if (!s.tex && !MakeShadow(s, w, h, (DXGI_FORMAT)fmt, true)) return nullptr;
    return &s;
}
static void EnsureOwnViews(TexInfo* t, void* res) {
    if (!t->ownSrv && (t->bind & D3D11_BIND_SHADER_RESOURCE)) g_dev->lpVtbl->CreateShaderResourceView(g_dev, (ID3D11Resource*)res, nullptr, &t->ownSrv);
    if (!t->ownRtv && (t->bind & D3D11_BIND_RENDER_TARGET)) g_dev->lpVtbl->CreateRenderTargetView(g_dev, (ID3D11Resource*)res, nullptr, &t->ownRtv);
}
static bool ScaledCopy(ID3D11Resource* dst, TexInfo* td, UINT dx, UINT dy, ID3D11Resource* src, TexInfo* ts, const D3D11_BOX* box) {
    if (!EnsureGpuObjects() || !ts || !td) return false;
    UINT sw = ts->w, sh = ts->h;
    UINT bx = box ? box->left : 0, by = box ? box->top : 0;
    UINT bw = box ? box->right - box->left : sw, bh = box ? box->bottom - box->top : sh;
    EnsureOwnViews(ts, src);
    // rounded: 424 * (1018 / 424) can come out as 1017.9999, and a copy with the wrong size silently does nothing
    float spw = roundf(sw * ts->fx + 2 * ts->ox), sph = roundf(sh * ts->fy + 2 * ts->oy);
    if (!ts->scaledRT) { spw = (float)sw; sph = (float)sh; }
    ID3D11ShaderResourceView* srcSrv = ts->ownSrv;
    if (!srcSrv) {
        Shadow* cp = TempRT((UINT)spw, (UINT)sph, ts->fmt);
        if (!cp) return false;
        g_real->lpVtbl->CopyResource(g_real, (ID3D11Resource*)cp->tex, src);
        srcSrv = cp->srv;
    }
    if (ts->scaledRT && !td->scaledRT && !box && dx == 0 && dy == 0 && td->w == ts->w && td->h == ts->h && ArtEligible(td) && td->fmt == ts->fmt &&
        ts->ox == 0 && ts->oy == 0) {
        UINT pw = (UINT)spw, ph = (UINT)sph;
        if (td->art.w != pw || td->art.h != ph || !td->art.tex) MakeShadow(td->art, pw, ph, (DXGI_FORMAT)td->fmt, true);
        if (td->art.tex) {
            g_real->lpVtbl->CopyResource(g_real, (ID3D11Resource*)td->art.tex, src);
            td->snapshotVersion = td->version;
        }
    }
    float fx = ts->scaledRT ? ts->fx : 1, fy = ts->scaledRT ? ts->fy : 1, ox = ts->scaledRT ? ts->ox : 0, oy = ts->scaledRT ? ts->oy : 0;
    float uv[4] = {(bx * fx + ox) / spw, (by * fy + oy) / sph, bw * fx / spw, bh * fy / sph};
    if (td->scaledRT) {
        EnsureOwnViews(td, dst);
        if (!td->ownRtv) return false;
        D3D11_VIEWPORT vp = {dx * td->fx + td->ox, dy * td->fy + td->oy, bw * td->fx, bh * td->fy, 0, 1};
        RunPass(srcSrv, spw, sph, uv, td->ownRtv, vp, SH_COPY);
        return true;
    }
    Shadow* tmp = TempRT(bw, bh, td->fmt);
    if (!tmp) return false;
    D3D11_VIEWPORT vp = {0, 0, (float)bw, (float)bh, 0, 1};
    RunPass(srcSrv, spw, sph, uv, tmp->rtv, vp, SH_COPY);
    D3D11_BOX b = {0, 0, 0, bw, bh, 1};
    g_real->lpVtbl->CopySubresourceRegion(g_real, dst, 0, dx, dy, 0, (ID3D11Resource*)tmp->tex, 0, &b);
    return true;
}
static void STDMETHODCALLTYPE W_CopyResource(ID3D11DeviceContext4* This, ID3D11Resource* dst, ID3D11Resource* src) {
    if (g_trace) Log("  CopyResource");
    {
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        TexInfo* td = FindTex(dst);
        TexInfo* ts = FindTex(src);
        bool sS = ts && ts->scaledRT, dS = td && td->scaledRT;
        if (td) td->version++;
        if (ts && td && (sS != dS || (sS && (ts->fx != td->fx || ts->fy != td->fy)))) {
            if (ScaledCopy(dst, td, 0, 0, src, ts, nullptr)) return;
            Log("CopyResource between scaled/unscaled textures failed (%ux%u -> %ux%u)", ts->w, ts->h, td->w, td->h);
        }
    }
    g_real->lpVtbl->CopyResource(g_real, dst, src);
}
static void STDMETHODCALLTYPE W_CopySubresourceRegion(ID3D11DeviceContext4* This, ID3D11Resource* dst, UINT ds, UINT x, UINT y, UINT z, ID3D11Resource* src,
                                                       UINT ss, const D3D11_BOX* box) {
    if (g_trace) Log("  CopySubresourceRegion at %u,%u", x, y);
    {
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        TexInfo* td = FindTex(dst);
        TexInfo* ts = FindTex(src);
        bool sS = ts && ts->scaledRT, dS = td && td->scaledRT;
        if (td) td->version++;
        if (sS && dS && (ts->fx != td->fx || ts->fy != td->fy) && ds == 0 && ss == 0) {
            if (ScaledCopy(dst, td, x, y, src, ts, box)) return;
        }
        if (sS && dS) {
            D3D11_BOX b;
            if (box) {
                b = *box;
                b.left = (UINT)(box->left * ts->fx + ts->ox); b.right = (UINT)(box->right * ts->fx + ts->ox);
                b.top = (UINT)(box->top * ts->fy + ts->oy); b.bottom = (UINT)(box->bottom * ts->fy + ts->oy);
            }
            g_real->lpVtbl->CopySubresourceRegion(g_real, dst, ds, (UINT)(x * td->fx + td->ox), (UINT)(y * td->fy + td->oy), z, src, ss, box ? &b : nullptr);
            return;
        }
        if (sS != dS && ts && td && ds == 0 && ss == 0) {
            if (ScaledCopy(dst, td, x, y, src, ts, box)) return;
            Log("CopySubresourceRegion between scaled/unscaled failed");
        }
    }
    g_real->lpVtbl->CopySubresourceRegion(g_real, dst, ds, x, y, z, src, ss, box);
}
static void STDMETHODCALLTYPE W_ClearState(ID3D11DeviceContext4* This) {
    g_real->lpVtbl->ClearState(g_real);
    for (UINT i = 0; i < 16; i++) SetLogSrv(i, nullptr);
    g_logVpN = g_logScN = 0;
    g_logPs = nullptr; g_logPsKind = 0; g_logPsCb = nullptr;
    g_curFx = g_curFy = 1; g_curOx = g_curOy = 0; g_curScaled = false;
}
static HRESULT STDMETHODCALLTYPE W_QueryInterface(ID3D11DeviceContext4* This, REFIID riid, void** out) {
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_ID3D11DeviceChild) || IsEqualGUID(riid, IID_ID3D11DeviceContext) ||
        IsEqualGUID(riid, IID_ID3D11DeviceContext1) || IsEqualGUID(riid, IID_ID3D11DeviceContext2) || IsEqualGUID(riid, IID_ID3D11DeviceContext3) ||
        IsEqualGUID(riid, IID_ID3D11DeviceContext4)) {
        g_real->lpVtbl->AddRef(g_real);
        *out = This;
        return S_OK;
    }
    return g_real->lpVtbl->QueryInterface(g_real, riid, out);
}
static void SetupWrapper(ID3D11DeviceContext* ctx) {
    ID3D11DeviceContext4* c4 = nullptr;
    if (FAILED(ctx->lpVtbl->QueryInterface(ctx, IID_ID3D11DeviceContext4, (void**)&c4)) || !c4) {
        Log("ID3D11DeviceContext4 not available - mod needs Windows 10 1809 or newer");
        return;
    }
    c4->lpVtbl->Release(c4);
    g_real = c4;
    FillCtxVtbl(&g_wrapVtbl);
    g_wrapVtbl.QueryInterface = W_QueryInterface;
    g_wrapVtbl.PSSetShaderResources = W_PSSetShaderResources;
    g_wrapVtbl.OMSetRenderTargets = W_OMSetRenderTargets;
    g_wrapVtbl.OMSetRenderTargetsAndUnorderedAccessViews = W_OMSetRenderTargetsAndUAVs;
    g_wrapVtbl.RSSetViewports = W_RSSetViewports;
    g_wrapVtbl.RSSetScissorRects = W_RSSetScissorRects;
    g_wrapVtbl.UpdateSubresource = W_UpdateSubresource;
    g_wrapVtbl.UpdateSubresource1 = W_UpdateSubresource1;
    g_wrapVtbl.Map = W_Map;
    g_wrapVtbl.Unmap = W_Unmap;
    g_wrapVtbl.CopyResource = W_CopyResource;
    g_wrapVtbl.CopySubresourceRegion = W_CopySubresourceRegion;
    g_wrapVtbl.RSGetViewports = W_RSGetViewports;
    g_wrapVtbl.RSGetScissorRects = W_RSGetScissorRects;
    g_wrapVtbl.PSGetShaderResources = W_PSGetShaderResources;
    g_wrapVtbl.ClearState = W_ClearState;
    g_wrapVtbl.PSSetShader = W_PSSetShader;
    g_wrapVtbl.PSSetConstantBuffers = W_PSSetConstantBuffers;
    g_wrapVtbl.Draw = W_Draw;
    g_wrapVtbl.DrawIndexed = W_DrawIndexed;
    g_wrap = new CtxWrap{&g_wrapVtbl, c4, 1};
}
static ID3D11DeviceContext* WrapCtx(ID3D11DeviceContext* real) {
    if (!g_wrap || !real) return real;
    void* r4 = nullptr;
    if (SUCCEEDED(real->lpVtbl->QueryInterface(real, IID_ID3D11DeviceContext4, &r4))) {
        ((IUnknown*)r4)->lpVtbl->Release((IUnknown*)r4);
        if (r4 == (void*)g_real) return (ID3D11DeviceContext*)g_wrap;
    }
    return real;
}

// =============================================================================================
// Device hooks
// =============================================================================================
#include "text.h"
static void(STDMETHODCALLTYPE* o_TexGetDesc)(ID3D11Texture2D*, D3D11_TEXTURE2D_DESC*);
static void o_TexDescRaw(ID3D11Texture2D* t, D3D11_TEXTURE2D_DESC* d) { if (o_TexGetDesc) o_TexGetDesc(t, d); else t->lpVtbl->GetDesc(t, d); }
static void STDMETHODCALLTYPE h_TexGetDesc(ID3D11Texture2D* t, D3D11_TEXTURE2D_DESC* d) {
    o_TexGetDesc(t, d);
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    TexInfo* i = FindTex(t);
    if (i && i->scaledRT) { d->Width = i->w; d->Height = i->h; }
}
static bool Contains(const BYTE* c, size_t n, const char* t) { return std::search(c, c + n, t, t + strlen(t)) != c + n; }
static bool ReadsPosition(const BYTE* c, size_t n) {   // the input signature marks SV_Position as read
    if (n < 32 || memcmp(c, "DXBC", 4)) return false;
    UINT cnt = *(const UINT*)(c + 28);
    for (UINT i = 0; i < cnt && 32 + (i + 1) * 4 <= n; i++) {
        UINT off = *(const UINT*)(c + 32 + i * 4);
        if ((size_t)off + 16 > n || memcmp(c + off, "ISGN", 4)) continue;
        UINT el = *(const UINT*)(c + off + 8);
        for (UINT e = 0; e < el; e++) {
            const BYTE* q = c + off + 16 + e * 24;
            if (q + 24 > c + n) return false;
            if (*(const UINT*)(q + 8) == 1 && q[21]) return true;
        }
    }
    return false;
}
static HRESULT (STDMETHODCALLTYPE* o_CreatePS)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11PixelShader**) = nullptr;
static HRESULT STDMETHODCALLTYPE h_CreatePS(ID3D11Device* d, const void* code, SIZE_T n, ID3D11ClassLinkage* l, ID3D11PixelShader** out) {
    HRESULT hr = o_CreatePS(d, code, n, l, out);
    if (SUCCEEDED(hr) && out && *out) {
        const BYTE* c = (const BYTE*)code;
        int kind = Contains(c, n, "ClampMaxSrcPos") ? PS_SCALER : 0;
        if (!kind && ReadsPosition(c, n)) {
            kind = Contains(c, n, "ClipAreaRect") && Contains(c, n, "AlphaClipperSize") ? PS_CLIP : 0;
            if (!kind) Log("note: a pixel shader of %u bytes uses the pixel position in a way this mod does not know", (unsigned)n);
        }
        if (kind) {
            (*out)->lpVtbl->AddRef(*out);
            g_specialPs.push_back({*out, kind});
            VLOG("game shader of %u bytes: %s", (unsigned)n, kind == PS_SCALER ? "screen scaler" : "clip area");
        }
    }
    if (SUCCEEDED(hr) && out && *out && g_cfg.verbose >= 3) {
        char fn[MAX_PATH];
        snprintf(fn, sizeof fn, "%sRanceX4K_ps_%p.cso", g_dir, (void*)*out);
        if (FILE* f = fopen(fn, "wb")) { fwrite(code, 1, n, f); fclose(f); }
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE h_CreateTexture2D(ID3D11Device* d, const D3D11_TEXTURE2D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture2D** out) {
    if (!desc || !out) return o_CreateTexture2D(d, desc, init, out);
    D3D11_TEXTURE2D_DESC nd = *desc;
    // render targets are enlarged by the screen scale (UAV targets excluded)
    bool native = g_logW > kInternalW && desc->Width == g_logW && desc->Height == g_logH;
    bool scale = !native && g_cfg.renderScale && g_S > 1.01f && (desc->BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL)) &&
                 !(desc->BindFlags & D3D11_BIND_UNORDERED_ACCESS) && desc->SampleDesc.Count == 1 && !init && desc->Width >= 16 &&
                 desc->Height >= 16 && desc->ArraySize == 1 && desc->MipLevels <= 1;
    if (scale) {
        UINT mx = desc->Width > desc->Height ? desc->Width : desc->Height;
        float f = g_S;
        if (mx * f > 16384) f = 16384.0f / mx;
        nd.Width = (UINT)lroundf(desc->Width * f);
        nd.Height = (UINT)lroundf(desc->Height * f);
        if (f < 1.01f) scale = false, nd = *desc;
    }
    HRESULT hr = o_CreateTexture2D(d, &nd, init, out);
    if (FAILED(hr) && scale) {
        Log("scaled render target %ux%u failed (0x%lx), using 1x", nd.Width, nd.Height, hr);
        scale = false;
        hr = o_CreateTexture2D(d, desc, init, out);
    }
    if (FAILED(hr) || !*out) return hr;
    if (!o_TexGetDesc) PatchSlot(*out, VT_OFF(ID3D11Texture2DVtbl, GetDesc), (void*)h_TexGetDesc, &o_TexGetDesc);
    auto info = std::make_unique<TexInfo>();
    info->id = g_nextId++;
    info->w = desc->Width; info->h = desc->Height; info->fmt = desc->Format; info->bind = desc->BindFlags;
    info->hires = native;
    info->usage = desc->Usage; info->mips = desc->MipLevels ? desc->MipLevels : 16; info->arr = desc->ArraySize;
    if (scale) {
        info->scaledRT = true;
        info->fx = (float)nd.Width / desc->Width;
        info->fy = (float)nd.Height / desc->Height;
        VLOG("render target %ux%u created at %ux%u", desc->Width, desc->Height, nd.Width, nd.Height);
    }
    if (init && desc->Usage == D3D11_USAGE_IMMUTABLE && desc->Format == DXGI_FORMAT_R8G8B8A8_UNORM && desc->ArraySize == 1)
        TextShadow(d, *desc, init, info->text);
    if (g_cfg.verbose && init && init->pSysMem && desc->Format == DXGI_FORMAT_R8G8B8A8_UNORM && desc->Width >= 32 && desc->Height >= 32) {
        // solid pictures that carry alpha 0: many different colours under "invisible" pixels
        UINT zero = 0, colour = 0, n = 0; DWORD last = 0;
        for (UINT y = 0; y < desc->Height; y += 3)
            for (UINT x = 0; x < desc->Width; x += 3, n++) {
                DWORD c = *(const DWORD*)((const BYTE*)init->pSysMem + (size_t)y * init->SysMemPitch + x * 4);
                if (c >> 24) continue;
                zero++;
                if (c != last) colour++;
                last = c;
            }
        if (colour * 4 > n) Log("alpha-0 picture %ux%u: %u%% alpha 0, sharp text %d", desc->Width, desc->Height, zero * 100 / n, info->text.srv != nullptr);
    }
    Tracker* tr = new Tracker{&g_trackerVtbl, 1, *out, info->id};
    (*out)->lpVtbl->SetPrivateDataInterface(*out, kTrackerGuid, (IUnknown*)tr);
    tr->lpVtbl->Release((IUnknown*)tr);
    std::unique_ptr<TexInfo> stale;
    {
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        auto& slot = g_tex[*out];
        stale = std::move(slot);
        slot = std::move(info);
    }
    if (stale) FreeTexInfo(stale.get());
    return hr;
}
static void STDMETHODCALLTYPE h_GetImmediateContext(ID3D11Device* d, ID3D11DeviceContext** out) {
    o_GetImmediateContext(d, out);
    if (out && *out) *out = WrapCtx(*out);
}
static void STDMETHODCALLTYPE h_GetImmediateContext1(ID3D11Device1* d, ID3D11DeviceContext1** out) {
    o_GetImmediateContext1(d, out);
    if (out && *out) *out = (ID3D11DeviceContext1*)WrapCtx((ID3D11DeviceContext*)*out);
}
static void STDMETHODCALLTYPE h_GetImmediateContext2(ID3D11Device2* d, ID3D11DeviceContext2** out) {
    o_GetImmediateContext2(d, out);
    if (out && *out) *out = (ID3D11DeviceContext2*)WrapCtx((ID3D11DeviceContext*)*out);
}
static void STDMETHODCALLTYPE h_GetImmediateContext3(ID3D11Device3* d, ID3D11DeviceContext3** out) {
    o_GetImmediateContext3(d, out);
    if (out && *out) *out = (ID3D11DeviceContext3*)WrapCtx((ID3D11DeviceContext*)*out);
}

// =============================================================================================
// Swap chain
// =============================================================================================
static HRESULT(STDMETHODCALLTYPE* o_Present)(IDXGISwapChain*, UINT, UINT);
static HRESULT(STDMETHODCALLTYPE* o_ResizeBuffers)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
static HRESULT(STDMETHODCALLTYPE* o_SetFullscreen)(IDXGISwapChain*, BOOL, IDXGIOutput*);
static HRESULT(STDMETHODCALLTYPE* o_ResizeTarget)(IDXGISwapChain*, const DXGI_MODE_DESC*);
static HRESULT(STDMETHODCALLTYPE* o_SCGetDesc)(IDXGISwapChain*, DXGI_SWAP_CHAIN_DESC*);
static HRESULT(STDMETHODCALLTYPE* o_FactCreateSC)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);

static void MonitorSize(UINT& w, UINT& h) {   // the engine's full screen always uses the primary monitor
    MONITORINFO mi = {sizeof mi};
    GetMonitorInfoA(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
    w = mi.rcMonitor.right - mi.rcMonitor.left; h = mi.rcMonitor.bottom - mi.rcMonitor.top;
}
// Back buffer = what the game asked for, times one common factor: DXGI stretches it to the window exactly as before.
static void PickBackbuffer(UINT logW, UINT logH, UINT& pw, UINT& ph) {
    UINT mw, mh;
    MonitorSize(mw, mh);
    float s = g_cfg.renderScale ? fminf((float)mw / logW, (float)mh / logH) : 1.0f;
    if (s < 1.01f) s = 1.0f;
    if (s > 4.0f) s = 4.0f;
    pw = (UINT)lroundf(logW * s); ph = (UINT)lroundf(logH * s);
}
static void ComputeScale() {
    UINT mw, mh;
    MonitorSize(mw, mh);
    g_bbScale = (float)g_physW / g_logW;
    float s = fminf((float)mw / kInternalW, (float)mh / kInternalH);
    g_S = g_cfg.renderScale && s > 1.01f ? fminf(s, 4.0f) : 1.0f;
    Log("screen %ux%u; back buffer: game %ux%u, real %ux%u (x%.3f); internal scale x%.3f", mw, mh, g_logW, g_logH, g_physW, g_physH, g_bbScale, g_S);
}
static void RegisterBackbuffer(IDXGISwapChain* sc) {
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->lpVtbl->GetBuffer(sc, 0, IID_ID3D11Texture2D, (void**)&bb)) || !bb) return;
    D3D11_TEXTURE2D_DESC d;
    if (o_TexGetDesc) o_TexGetDesc(bb, &d); else bb->lpVtbl->GetDesc(bb, &d);
    if (!o_TexGetDesc) PatchSlot(bb, VT_OFF(ID3D11Texture2DVtbl, GetDesc), (void*)h_TexGetDesc, &o_TexGetDesc);
    auto info = std::make_unique<TexInfo>();
    info->id = g_nextId++;
    info->w = g_logW; info->h = g_logH; info->fmt = d.Format; info->bind = d.BindFlags; info->usage = d.Usage;
    info->isBackbuffer = true;
    info->hires = d.Width > kInternalW;
    info->scaledRT = d.Width != g_logW || d.Height != g_logH;
    info->fx = (float)d.Width / g_logW; info->fy = (float)d.Height / g_logH;
    {
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        auto& slot = g_tex[bb];
        if (slot) FreeTexInfo(slot.get());
        slot = std::move(info);
    }
    bb->lpVtbl->Release(bb);
}

// =============================================================================================
// On-screen messages
// =============================================================================================
static std::mutex g_osdMx;
static std::wstring g_osdText;
static DWORD g_osdUntil = 0;
static bool g_osdDirty = false;
static Shadow g_osdTex;
static ID3D11RenderTargetView* g_bbRtv = nullptr;
static void OsdShow(const wchar_t* text, DWORD ms = 2500, bool force = false) {
    if (!g_cfg.osd && !force) return;
    std::lock_guard<std::mutex> lk(g_osdMx);
    g_osdText = text;
    g_osdUntil = GetTickCount() + ms;
    g_osdDirty = true;
}
static bool BuildOsdTexture(const std::wstring& text) {
    int fh = (int)(g_physH / 42);
    if (fh < 16) fh = 16;
    HDC dc = CreateCompatibleDC(nullptr);
    HFONT font = CreateFontW(-fh, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    HGDIOBJ oldF = SelectObject(dc, font);
    RECT tr = {0, 0, 0, 0};
    DrawTextW(dc, text.c_str(), -1, &tr, DT_CALCRECT | DT_NOPREFIX);
    int pad = fh / 2;
    int w = tr.right + pad * 2, h = tr.bottom + pad * 2 - fh / 8;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldB = SelectObject(dc, bmp);
    memset(bits, 0, (size_t)w * h * 4);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT dr = {pad, pad - fh / 16, w - pad, h};
    DrawTextW(dc, text.c_str(), -1, &dr, DT_NOPREFIX);
    GdiFlush();
    std::vector<DWORD> px((size_t)w * h);
    const BYTE* src = (const BYTE*)bits;
    float rad = pad * 0.8f, bgA = 0.66f;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float cov = src[((size_t)y * w + x) * 4 + 1] / 255.0f;
            float dx = fmaxf(0, fmaxf(rad - x - 0.5f, x + 0.5f - (w - rad)));
            float dy = fmaxf(0, fmaxf(rad - y - 0.5f, y + 0.5f - (h - rad)));
            float box = fminf(1, fmaxf(0, rad - sqrtf(dx * dx + dy * dy) + 0.5f));
            float a = cov + bgA * box * (1 - cov);
            float c = a > 0 ? (cov + 0.07f * bgA * box * (1 - cov)) / a : 0;
            BYTE cb = (BYTE)(fminf(1, c) * 255), ab = (BYTE)(fminf(1, a) * 255);
            px[(size_t)y * w + x] = cb | (cb << 8) | ((DWORD)(BYTE)fminf(255, cb + 8) << 16) | ((DWORD)ab << 24);
        }
    SelectObject(dc, oldB); SelectObject(dc, oldF);
    DeleteObject(bmp); DeleteObject(font); DeleteDC(dc);
    g_osdTex.Release();
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = {px.data(), (UINT)w * 4, 0};
    if (FAILED(o_CreateTexture2D(g_dev, &d, &init, &g_osdTex.tex))) return false;
    if (FAILED(g_dev->lpVtbl->CreateShaderResourceView(g_dev, (ID3D11Resource*)g_osdTex.tex, nullptr, &g_osdTex.srv))) { g_osdTex.Release(); return false; }
    g_osdTex.w = w; g_osdTex.h = h;
    return true;
}
static void DrawOsd(IDXGISwapChain* sc) {
    DWORD now = GetTickCount();
    std::wstring text;
    bool dirty;
    DWORD until;
    {
        std::lock_guard<std::mutex> lk(g_osdMx);
        if (!g_osdUntil || (LONG)(g_osdUntil - now) <= 0) return;
        text = g_osdText; dirty = g_osdDirty; until = g_osdUntil;
        g_osdDirty = false;
    }
    if (!EnsureGpuObjects()) return;
    if (dirty && !BuildOsdTexture(text)) return;
    if (!g_osdTex.srv) return;
    if (!g_bbRtv) {
        ID3D11Texture2D* bb = nullptr;
        if (FAILED(sc->lpVtbl->GetBuffer(sc, 0, IID_ID3D11Texture2D, (void**)&bb)) || !bb) return;
        g_dev->lpVtbl->CreateRenderTargetView(g_dev, (ID3D11Resource*)bb, nullptr, &g_bbRtv);
        bb->lpVtbl->Release(bb);
        if (!g_bbRtv) return;
    }
    float fade = fminf(1.0f, (LONG)(until - now) / 350.0f);
    float m = (float)(g_physH / 40);
    float uv[4] = {0, 0, 1, 1};
    D3D11_VIEWPORT vp = {m, m, (float)g_osdTex.w, (float)g_osdTex.h, 0, 1};
    RunPass(g_osdTex.srv, (float)g_osdTex.w, (float)g_osdTex.h, uv, g_bbRtv, vp, SH_OSD, fade);
}
static const wchar_t* kFilterNames[] = {L"Game default (off)", L"Nearest", L"Bilinear", L"Bicubic", L"Lanczos-2", L"Lanczos-3", L"FSR 1.0"};
static void OsdStatus() {
    wchar_t b[200];
    if (g_cfg.artFilter == 0) swprintf(b, 200, L"Upscaler: %ls", kFilterNames[0]);
    else if (g_cfg.sharpen > 0) swprintf(b, 200, L"Upscaler: %ls  \x00B7  Sharpen %d%%", kFilterNames[g_cfg.artFilter], g_cfg.sharpen);
    else swprintf(b, 200, L"Upscaler: %ls  \x00B7  Sharpen off", kFilterNames[g_cfg.artFilter]);
    OsdShow(b);
}

// Hotkeys come from the game window's own key messages.
static std::atomic<unsigned> g_keyQueue{0}, g_keyShift{0};
static void OnGameKeyMessage(const MSG* m) {
    if (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN) return;
    if (m->lParam & (1 << 30)) return;
    int act = -1;
    for (int i = 0; i < 6; i++) if ((int)m->wParam == g_cfg.keys[i]) { act = i; break; }
    if (act < 0) return;
    unsigned bit = 1u << act;
    if (GetKeyState(VK_SHIFT) < 0) g_keyShift |= bit; else g_keyShift &= ~bit;
    g_keyQueue |= bit;
}
static bool g_keyShiftNow = false;
enum { K_FILTER, K_SHARPEN, K_COMPARE, K_OSD, K_TEXT, K_TRACE };
static bool KeyPressed(int act) {
    unsigned bit = 1u << act;
    if (!(g_keyQueue.fetch_and(~bit) & bit)) return false;
    g_keyShiftNow = (g_keyShift & bit) != 0;
    return true;
}
static void Hotkeys() {
    if (!g_cfg.hotkeys) { g_keyQueue = 0; return; }
    bool& shift = g_keyShiftNow;
    if (KeyPressed(K_FILTER)) {
        g_cfg.artFilter = (g_cfg.artFilter + (shift ? 6 : 1)) % 7;
        IniPut("ArtFilter", g_cfg.artFilter);
        g_artGen++;
        Log("art filter: %ls", kFilterNames[g_cfg.artFilter]);
        OsdStatus();
    }
    if (KeyPressed(K_SHARPEN)) {
        g_cfg.sharpen = shift ? (g_cfg.sharpen >= 10 ? g_cfg.sharpen - 10 : 100) : (g_cfg.sharpen + 10 > 100 ? 0 : g_cfg.sharpen + 10);
        IniPut("Sharpen", g_cfg.sharpen);
        g_artGen++;
        Log("sharpen: %d%%", g_cfg.sharpen);
        OsdStatus();
    }
    if (KeyPressed(K_TRACE) && g_cfg.verbose) { g_trace = true; Log("=== trace frame %d", g_frame); return; }
    if (KeyPressed(K_COMPARE)) {
        g_compare = !g_compare;
        Log("compare: %s", g_compare ? "on" : "off");
        OsdShow(g_compare ? L"Compare: original game look (press again to return)" : L"Compare off: mod active");
    }
    if (KeyPressed(K_TEXT)) {
        g_cfg.nativeText = !g_cfg.nativeText;
        IniPut("NativeText", g_cfg.nativeText);
        Log("native text: %d", g_cfg.nativeText);
        OsdShow(!g_cfg.nativeText ? L"Sharp text: off" : g_textHooks ? L"Sharp text: on" : L"Sharp text: on after a restart of the game");
    }
    if (KeyPressed(K_OSD)) {
        g_cfg.osd = !g_cfg.osd;
        IniPut("OSD", g_cfg.osd);
        OsdShow(g_cfg.osd ? L"On-screen messages: on" : L"On-screen messages: off", 1800, true);
    }
}

// =============================================================================================
// Present, swap chain, device
// =============================================================================================
static const UINT kCmdFullscreen = 40001;   // the engine's own Alt+Enter command (accelerator table 9)
static bool g_fsRequested = false;
static void AutoFullscreen() {   // once, after the first frames: ask the engine for its own full-screen mode
    if (g_fsRequested || !g_cfg.borderless || !g_gameWnd || g_frame < 3) return;
    g_fsRequested = true;
    LONG st = GetWindowLongA(g_gameWnd, GWL_STYLE);
    if ((st & WS_CAPTION) != WS_CAPTION) { Log("already full screen (style 0x%lx)", st); return; }
    Log("asking the game for full screen");
    PostMessageA(g_gameWnd, WM_COMMAND, MAKEWPARAM(kCmdFullscreen, 1), 0);
}
static DWORD g_statT = 0;
static HRESULT STDMETHODCALLTYPE h_Present(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (sc != g_swap || !g_real) return o_Present(sc, sync, flags);
    if (g_trace) Log("=== Present");
    if (g_trace && g_cfg.verbose >= 2) {
        ID3D11Texture2D* bb = nullptr;
        if (SUCCEEDED(sc->lpVtbl->GetBuffer(sc, 0, IID_ID3D11Texture2D, (void**)&bb)) && bb) { DumpTexture((ID3D11Resource*)bb, "backbuffer"); bb->lpVtbl->Release(bb); }
        if (g_logSrv[0]) { if (ID3D11Resource* r = (ID3D11Resource*)ViewResource(g_logSrv[0])) DumpTexture(r, "lastsource"); }
    }
    if (!(flags & DXGI_PRESENT_TEST)) DrawOsd(sc);
    HRESULT hr = o_Present(sc, sync, flags);
    static bool tracing = false;
    if (tracing) { g_trace = false; tracing = false; }
    if (g_trace) tracing = true;
    if (g_frame == 0) OsdShow(L"RanceX4K active  \x00B7  Home upscaler, End sharpen, Insert compare, Delete messages", 4000);
    g_frame++;
    g_bbClearedThisFrame = false;
    g_artBudget = 24;
    AutoFullscreen();
    Hotkeys();
    {
        std::vector<DeadTex> dead;
        { std::lock_guard<std::mutex> ld(g_deadMx); dead.swap(g_dead); }
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        for (auto& d : dead) {
            auto it = g_tex.find(d.key);
            if (it != g_tex.end() && it->second->id == d.id) {
                FreeTexInfo(it->second.get());
                g_tex.erase(it);
            }
        }
    }
    if (g_cfg.verbose && GetTickCount() - g_statT > 5000) {
        g_statT = GetTickCount();
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        size_t shadows = 0;
        double mb = 0;
        for (auto& kv : g_tex) if (kv.second->art.tex) { shadows++; mb += kv.second->art.w * (double)kv.second->art.h * 4 / 1048576; }
        MEMORYSTATUSEX ms = {sizeof ms};
        GlobalMemoryStatusEx(&ms);
        RECT cr = {};
        if (g_gameWnd) GetClientRect(g_gameWnd, &cr);
        Log("frame %d: textures %u, art copies %u (%.0f MB, made %d), free address space %llu MB, client %ldx%ld", g_frame, (unsigned)g_tex.size(),
            (unsigned)shadows, mb, g_statArt, (unsigned long long)(ms.ullAvailVirtual >> 20), cr.right, cr.bottom);
        Log("text: %d characters (%.1f ms), %d textures, %d rejected, %d blits, %d twins", (int)g_stGlyph, g_stGlyphUs / 1000.0, (int)g_stTex, (int)g_stReject,
            (int)g_stBlit, (int)g_twinCount);
    }
    return hr;
}
static void DropBackbuffer() {   // let go of everything we hold on the current back buffer
    if (g_bbRtv) { g_bbRtv->lpVtbl->Release(g_bbRtv); g_bbRtv = nullptr; }
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    for (auto it = g_tex.begin(); it != g_tex.end();)
        if (it->second->isBackbuffer) { FreeTexInfo(it->second.get()); it = g_tex.erase(it); } else ++it;
}
static HRESULT STDMETHODCALLTYPE h_ResizeBuffers(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl) {
    if (sc != g_swap) return o_ResizeBuffers(sc, n, w, h, f, fl);
    if (w && h) { g_logW = w; g_logH = h; }
    UINT pw, ph;
    PickBackbuffer(g_logW, g_logH, pw, ph);
    DropBackbuffer();
    HRESULT hr = o_ResizeBuffers(sc, n, pw, ph, f, fl);
    Log("ResizeBuffers game %ux%u -> %ux%u hr=0x%lx", w, h, pw, ph, hr);
    if (SUCCEEDED(hr)) {
        DXGI_SWAP_CHAIN_DESC d;
        o_SCGetDesc(sc, &d);
        g_physW = d.BufferDesc.Width; g_physH = d.BufferDesc.Height;
        ComputeScale();
    }
    RegisterBackbuffer(sc);
    return hr;
}
static HRESULT STDMETHODCALLTYPE h_SetFullscreen(IDXGISwapChain* sc, BOOL fs, IDXGIOutput* o) {
    if (fs) { Log("exclusive full screen request ignored"); return S_OK; }
    return o_SetFullscreen(sc, fs, o);
}
static HRESULT STDMETHODCALLTYPE h_SCGetDesc(IDXGISwapChain* sc, DXGI_SWAP_CHAIN_DESC* d) {
    HRESULT hr = o_SCGetDesc(sc, d);
    if (SUCCEEDED(hr) && d && sc == g_swap && g_logW) { d->BufferDesc.Width = g_logW; d->BufferDesc.Height = g_logH; }
    return hr;
}
static HRESULT STDMETHODCALLTYPE h_FactCreateSC(IDXGIFactory* f, IUnknown* dev, DXGI_SWAP_CHAIN_DESC* d, IDXGISwapChain** out) {
    // only the game's own swap chain (drivers and overlays create theirs through the same factory class)
    bool ours = d && out && dev == (IUnknown*)g_dev && d->BufferDesc.Width >= 640 && d->BufferDesc.Height >= 360;
    if (!ours) return o_FactCreateSC(f, dev, d, out);
    DXGI_SWAP_CHAIN_DESC nd = *d;
    DropBackbuffer();
    g_logW = d->BufferDesc.Width; g_logH = d->BufferDesc.Height;
    PickBackbuffer(g_logW, g_logH, nd.BufferDesc.Width, nd.BufferDesc.Height);
    nd.Windowed = TRUE;
    HRESULT hr = o_FactCreateSC(f, dev, &nd, out);
    Log("CreateSwapChain: game %ux%u windowed=%d -> %ux%u hr=0x%lx", g_logW, g_logH, d->Windowed, nd.BufferDesc.Width, nd.BufferDesc.Height, hr);
    if (FAILED(hr) && nd.BufferDesc.Width != d->BufferDesc.Width) {
        nd.BufferDesc.Width = d->BufferDesc.Width; nd.BufferDesc.Height = d->BufferDesc.Height;
        hr = o_FactCreateSC(f, dev, &nd, out);
        Log("retried at the game's size: hr=0x%lx", hr);
    }
    if (FAILED(hr) || !*out) return hr;
    IDXGISwapChain* sc = *out;
    g_swap = sc;
    g_gameWnd = d->OutputWindow;
    g_physW = nd.BufferDesc.Width; g_physH = nd.BufferDesc.Height;
    ComputeScale();
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, Present), (void*)h_Present, &o_Present);
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, ResizeBuffers), (void*)h_ResizeBuffers, &o_ResizeBuffers);
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, SetFullscreenState), (void*)h_SetFullscreen, &o_SetFullscreen);
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, GetDesc), (void*)h_SCGetDesc, &o_SCGetDesc);
    RegisterBackbuffer(sc);
    f->lpVtbl->MakeWindowAssociation(f, nd.OutputWindow, DXGI_MWA_NO_ALT_ENTER);   // Alt+Enter stays the engine's
    return hr;
}
template <class T> static void Rel(T*& p) { if (p) { p->lpVtbl->Release(p); p = nullptr; } }
// The engine can rebuild Direct3D (its full-screen switch has a path for it): drop everything tied to the old device.
static void ForgetDevice() {
    if (!g_dev) return;
    Log("the game made a new device: releasing the old one's objects");
    DropBackbuffer();
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    for (UINT i = 0; i < 16; i++) SetLogSrv(i, nullptr);
    for (auto& kv : g_tex) FreeTexInfo(kv.second.get());
    g_tex.clear();
    { std::lock_guard<std::mutex> ld(g_deadMx); g_dead.clear(); }
    for (auto& s : g_pool) s.Release();
    g_pool.clear();
    for (auto& kv : g_tempRT) kv.second.Release();
    g_tempRT.clear();
    g_osdTex.Release(); g_osdDirty = true;
    Rel(g_vs); for (auto& p : g_ps) Rel(p);
    for (auto& p : g_specialPs) Rel(p.ps);
    g_specialPs.clear();
    for (auto& c : g_psConst) Rel(c.buf);
    g_psConst.clear();
    Rel(g_clipCb);
    g_logPs = nullptr; g_logPsKind = 0; g_logPsCb = nullptr;
    Rel(g_linear); Rel(g_raster); Rel(g_noBlend); Rel(g_alphaBlend); Rel(g_noDepth); Rel(g_cb); Rel(g_def);
    g_gpuReady = g_gpuFailed = false;
    g_logVpN = g_logScN = 0;
    g_curFx = g_curFy = 1; g_curOx = g_curOy = 0; g_curScaled = false;
    g_swap = nullptr; g_real = nullptr; g_wrap = nullptr; g_dev = nullptr;
}
static void HookDevice(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    g_dev = dev;
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreatePixelShader), (void*)h_CreatePS, &o_CreatePS);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateTexture2D), (void*)h_CreateTexture2D, &o_CreateTexture2D);
    o_CreateDeferred = dev->lpVtbl->CreateDeferredContext;
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, GetImmediateContext), (void*)h_GetImmediateContext, &o_GetImmediateContext);
    SetupWrapper(ctx);
    IDXGIDevice* dx = nullptr;
    if (SUCCEEDED(dev->lpVtbl->QueryInterface(dev, IID_IDXGIDevice, (void**)&dx))) {
        IDXGIAdapter* ad = nullptr;
        if (SUCCEEDED(dx->lpVtbl->GetAdapter(dx, &ad))) {
            IDXGIFactory* f = nullptr;
            if (SUCCEEDED(ad->lpVtbl->GetParent(ad, IID_IDXGIFactory, (void**)&f))) {
                PatchSlot(f, VT_OFF(IDXGIFactoryVtbl, CreateSwapChain), (void*)h_FactCreateSC, &o_FactCreateSC);
                f->lpVtbl->Release(f);
            }
            ad->lpVtbl->Release(ad);
        }
        dx->lpVtbl->Release(dx);
    }
}
extern "C" HRESULT WINAPI D3D11CreateDevice(IDXGIAdapter* a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags, const D3D_FEATURE_LEVEL* fl, UINT nfl, UINT sdk,
                                            ID3D11Device** dev, D3D_FEATURE_LEVEL* outFl, ID3D11DeviceContext** ctx) {
    auto real = (PFN_CreateDevice)GetProcAddress(RealD3D11(), "D3D11CreateDevice");
    HMODULE caller = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)__builtin_return_address(0), &caller);
    HRESULT hr = real(a, t, sw, flags, fl, nfl, sdk, dev, outFl, ctx);
    if (caller == GetModuleHandleA(nullptr) && SUCCEEDED(hr) && dev && *dev && ctx && *ctx) {
        ForgetDevice();
        Log("game device created (flags 0x%x, feature level 0x%x)", flags, outFl ? *outFl : 0);
        HookDevice(*dev, *ctx);
        *ctx = WrapCtx(*ctx);
    }
    return hr;
}
extern "C" HRESULT WINAPI D3D11CreateDeviceAndSwapChain(IDXGIAdapter* a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags, const D3D_FEATURE_LEVEL* fl, UINT nfl,
                                                        UINT sdk, const DXGI_SWAP_CHAIN_DESC* sd, IDXGISwapChain** sc, ID3D11Device** dev,
                                                        D3D_FEATURE_LEVEL* outFl, ID3D11DeviceContext** ctx) {
    auto real = (PFN_CreateDeviceAndSwapChain)GetProcAddress(RealD3D11(), "D3D11CreateDeviceAndSwapChain");
    return real(a, t, sw, flags, fl, nfl, sdk, sd, sc, dev, outFl, ctx);
}

// =============================================================================================
// Borderless: the engine's full screen (0x4a1a80) removes the frame and covers SM_CXSCREEN x SM_CYSCREEN, after
// switching the display mode through DirectDraw (0x6cd4b0) or, if that is unavailable, ChangeDisplaySettings
// (0x6cd960: smallest mode that fits the stage; skipped at 0x6cd890 when that already is the desktop mode).
// So: no DirectDraw, and the desktop mode is the only mode on offer.
// =============================================================================================
static const GUID kClsidDirectDraw = {0xD7B70EE0, 0x4340, 0x11CF, {0xB0, 0x63, 0x00, 0x20, 0xAF, 0xC2, 0xCD, 0x35}};
static decltype(&CoCreateInstance) o_CoCreateInstance;
static HRESULT WINAPI h_CoCreateInstance(REFCLSID c, LPUNKNOWN outer, DWORD ctx, REFIID iid, LPVOID* out) {
    if (IsEqualGUID(c, kClsidDirectDraw)) {
        Log("DirectDraw display-mode switch blocked");
        if (out) *out = nullptr;
        return REGDB_E_CLASSNOTREG;
    }
    return o_CoCreateInstance(c, outer, ctx, iid, out);
}
static decltype(&EnumDisplaySettingsA) o_EnumDisplaySettingsA;
static BOOL WINAPI h_EnumDisplaySettingsA(LPCSTR dev, DWORD i, DEVMODEA* m) {
    if (i == ENUM_CURRENT_SETTINGS || i == ENUM_REGISTRY_SETTINGS) return o_EnumDisplaySettingsA(dev, i, m);
    if (i > 0 || !m) return FALSE;
    DEVMODEA cur = {};
    cur.dmSize = sizeof cur;
    if (!o_EnumDisplaySettingsA(dev, ENUM_CURRENT_SETTINGS, &cur)) return FALSE;
    *m = cur;
    return TRUE;
}
static decltype(&ChangeDisplaySettingsA) o_ChangeDisplaySettingsA;
static LONG WINAPI h_ChangeDisplaySettingsA(DEVMODEA* m, DWORD f) {
    if (m) Log("display mode change to %lux%lu blocked", m->dmPelsWidth, m->dmPelsHeight);
    return DISP_CHANGE_SUCCESSFUL;   // never changed, so there is nothing to restore either
}
static decltype(&PeekMessageA) o_PeekMessageA;
static BOOL WINAPI h_PeekMessageA(LPMSG m, HWND hw, UINT a, UINT b, UINT rem) {
    BOOL r = o_PeekMessageA(m, hw, a, b, rem);
    if (r && (rem & PM_REMOVE) && m->hwnd == g_gameWnd && g_gameWnd) OnGameKeyMessage(m);
    return r;
}
static decltype(&SetWindowPos) o_SetWindowPos;
static BOOL WINAPI h_SetWindowPos(HWND hw, HWND after, int x, int y, int w, int h, UINT f) {
    if (hw == g_gameWnd) VLOG("SetWindowPos %d,%d %dx%d after=%d flags 0x%x", x, y, w, h, (int)(INT_PTR)after, f);
    return o_SetWindowPos(hw, after, x, y, w, h, f);
}
static void InstallHooks() {
    HMODULE exe = GetModuleHandleA(nullptr);
#define IAT(dll, fn) if (!(o_##fn = (decltype(o_##fn))PatchIat(exe, dll, #fn, (void*)h_##fn))) Log("import %s not found", #fn);
    IAT("ole32.dll", CoCreateInstance)
    IAT("USER32.dll", EnumDisplaySettingsA)
    IAT("USER32.dll", ChangeDisplaySettingsA)
    IAT("USER32.dll", PeekMessageA)
    IAT("USER32.dll", SetWindowPos)
#undef IAT
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        InitDir(inst);
        LoadConfig();
        LogOpen("RanceX4K.log");
        char exe[MAX_PATH];
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        Log("RanceX4K loaded into %s", exe);
        Log("config: Borderless=%d RenderScale=%d ArtFilter=%d Sharpen=%d NativeText=%d DpiAware=%d", g_cfg.borderless, g_cfg.renderScale, g_cfg.artFilter,
            g_cfg.sharpen, g_cfg.nativeText, g_cfg.dpiAware);
        ResolveForwards();
        if (g_cfg.dpiAware) {   // same as the HIGHDPIAWARE compatibility flag; must come before the first window
            typedef BOOL(WINAPI * PFN)(HANDLE);
            auto p = (PFN)GetProcAddress(GetModuleHandleA("user32.dll"), "SetProcessDpiAwarenessContext");
            if (p) p((HANDLE)-2);   // DPI_AWARENESS_CONTEXT_SYSTEM_AWARE
        }
        InstallHooks();
        InstallTextHooks();
        CloseHandle(CreateThread(nullptr, 0, ShaderThread, nullptr, 0, nullptr));
    }
    return TRUE;
}
