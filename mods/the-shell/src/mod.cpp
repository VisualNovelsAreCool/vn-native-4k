// ShellUpscale: d3d11.dll proxy for The Shell Part I: Inferno (Artemis Engine, 64-bit).
//  - Borderless fullscreen window at the monitor's resolution (DPI aware), mouse mapped back for the engine.
//  - Native-resolution rendering: the engine's 1280x720 render targets and back buffer are created at screen size.
//  - Art upscaling: each 2D texture gets a one-time hi-res copy (FSR 1.0 / Lanczos / bicubic ...).
//  - Native-resolution text: every new glyph is rasterized again by the engine's own FreeType face at the
//    screen scale, its outline rebuilt at that scale, and placed into a hi-res copy of the glyph atlas.
#include "common.h"
#include <d3d11_3.h>
#include <d3dcompiler.h>
#include <mmsystem.h>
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
    int borderless = 1;
    int renderScale = 1;
    int nativeText = 1;
    int artFilter = 6;     // 0 game default, 1 nearest, 2 bilinear, 3 bicubic, 4 lanczos2, 5 lanczos3, 6 FSR
    int sharpen = 25;
    int monitor = 0;
    int hotkeys = 1;
    int verbose = 0;
    int blockExclusive = 1;
    int osd = 1;
    int skipIntro = 1;
    int keys[5] = {};   // art filter, sharpen, compare, OSD, trace (virtual-key codes)
} g_cfg;
struct D3D11_TEXTURE2D_DESC; static void OnSkipTexture(const D3D11_TEXTURE2D_DESC* d);
static const char* kSec = "Shell";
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
    snprintf(g_iniPath, sizeof g_iniPath, "%sShellUpscale.ini", g_dir);
    if (GetFileAttributesA(g_iniPath) == INVALID_FILE_ATTRIBUTES) {
        if (FILE* f = fopen(g_iniPath, "w")) {
            fputs("; ShellUpscale settings. Hotkeys in game: Home / Shift+Home = art filter, End / Shift+End = sharpening,\n"
                  "; Insert = compare with the unmodded look (art + text), Delete = on-screen messages on/off.\n"
                  "; (The game itself uses F1-F12, so the mod keeps off them.)\n"
                  "[Shell]\n"
                  "; 1 = borderless window covering the whole monitor\n"
                  "Borderless=1\n"
                  "; Monitor for the borderless window: 0 = primary, 1/2/3... = that monitor\n"
                  "Monitor=0\n"
                  "; 1 = render the game at your screen resolution instead of 1280x720\n"
                  "RenderScale=1\n"
                  "; 1 = draw all text natively at your screen resolution\n"
                  "NativeText=1\n"
                  "; Upscaler for 2D art: 0 game default, 1 nearest, 2 bilinear, 3 bicubic, 4 Lanczos-2, 5 Lanczos-3, 6 FSR 1.0\n"
                  "ArtFilter=6\n"
                  "; Sharpening (RCAS) on upscaled art, 0-100 (0 = off)\n"
                  "Sharpen=25\n"
                  "; 1 = ignore requests for exclusive fullscreen and stay borderless\n"
                  "BlockExclusiveFullscreen=1\n"
                  "; 1 = fast-forward the logos before the title menu (hold Shift while the game starts to watch them)\n"
                  "SkipIntro=1\n"
                  "; 1 = show a small on-screen message when a setting changes (Delete toggles)\n"
                  "OSD=1\n"
                  "; 1 = mod hotkeys on. Keys: F1-F24, Home, End, Insert, Delete, Pause, ScrollLock, PageUp, PageDown,\n"
                  "; a letter or digit, or a virtual-key code number\n"
                  "Hotkeys=1\n"
                  "KeyArtFilter=Home\n"
                  "KeySharpen=End\n"
                  "KeyCompare=Insert\n"
                  "KeyOSD=Delete\n"
                  "; 1 = detailed log in ShellUpscale.log (Pause then logs one frame)\n"
                  "Verbose=0\n",
                  f);
            fclose(f);
        }
    }
    g_cfg.borderless = IniInt("Borderless", 1);
    g_cfg.renderScale = IniInt("RenderScale", 1);
    g_cfg.nativeText = IniInt("NativeText", 1);
    g_cfg.artFilter = IniInt("ArtFilter", 6);
    g_cfg.sharpen = IniInt("Sharpen", 25);
    g_cfg.monitor = IniInt("Monitor", 0);
    g_cfg.hotkeys = IniInt("Hotkeys", 1);
    g_cfg.verbose = IniInt("Verbose", 0);
    g_cfg.blockExclusive = IniInt("BlockExclusiveFullscreen", 1);
    g_cfg.osd = IniInt("OSD", 1);
    g_cfg.skipIntro = IniInt("SkipIntro", 1);
    { char tmp[16]; if (!GetPrivateProfileStringA(kSec, "SkipIntro", "", tmp, sizeof tmp, g_iniPath)) IniPut("SkipIntro", 1); }
    {
        static const char* names[5] = {"KeyArtFilter", "KeySharpen", "KeyCompare", "KeyOSD", "KeyTrace"};
        static const char* defs[5] = {"Home", "End", "Insert", "Delete", "Pause"};
        for (int i = 0; i < 5; i++) {
            char tmp[32];
            if (i < 4 && !GetPrivateProfileStringA(kSec, names[i], "", tmp, sizeof tmp, g_iniPath)) WritePrivateProfileStringA(kSec, names[i], defs[i], g_iniPath);
            GetPrivateProfileStringA(kSec, names[i], defs[i], tmp, sizeof tmp, g_iniPath);
            g_cfg.keys[i] = ParseKey(tmp);
            if (!g_cfg.keys[i]) g_cfg.keys[i] = ParseKey(defs[i]);
        }
    }
    if (g_cfg.artFilter < 0 || g_cfg.artFilter > 6) g_cfg.artFilter = 6;
    if (g_cfg.sharpen < 0) g_cfg.sharpen = 0;
    if (g_cfg.sharpen > 100) g_cfg.sharpen = 100;
}
#define VLOG(...) do { if (g_cfg.verbose) Log(__VA_ARGS__); } while (0)

// =============================================================================================
// Screen geometry
// =============================================================================================
static const UINT kInternalW = 1280, kInternalH = 720;   // the engine's stage size (system.ini)
static HWND g_gameWnd = nullptr;
static RECT g_monRect = {};
static UINT g_logW = 0, g_logH = 0;      // back buffer size the game asked for
static UINT g_physW = 0, g_physH = 0;    // back buffer size we actually use
static float g_bbScale = 1, g_bbOffX = 0, g_bbOffY = 0;
static float g_S = 1;                    // render-target scale
static float g_textS = 0;                // glyph scale (fixed once set)
static bool g_compare = false;
static std::atomic<int> g_artGen{1};

struct MonPick { int want, idx; RECT r; };
static BOOL CALLBACK MonEnum(HMONITOR m, HDC, LPRECT, LPARAM lp) {
    MonPick* c = (MonPick*)lp;
    if (++c->idx == c->want) {
        MONITORINFO mi = {sizeof mi};
        GetMonitorInfoA(m, &mi);
        c->r = mi.rcMonitor;
        return FALSE;
    }
    return TRUE;
}
static RECT PickMonitor() {
    MonPick c = {g_cfg.monitor, 0, {}};
    if (c.want > 0) {
        EnumDisplayMonitors(nullptr, nullptr, MonEnum, (LPARAM)&c);
        if (c.r.right > c.r.left) return c.r;
    }
    HMONITOR m = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {sizeof mi};
    GetMonitorInfoA(m, &mi);
    return mi.rcMonitor;
}

// =============================================================================================
// Texture tracking
// =============================================================================================
struct Shadow {
    ID3D11Texture2D* tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    UINT w = 0, h = 0;
    void Release() {
        if (srv) srv->lpVtbl->Release(srv);
        if (rtv) rtv->lpVtbl->Release(rtv);
        if (tex) tex->lpVtbl->Release(tex);
        srv = nullptr; rtv = nullptr; tex = nullptr; w = h = 0;
    }
};
struct TexInfo {
    UINT64 id = 0;
    UINT w = 0, h = 0, fmt = 0, bind = 0, usage = 0, mips = 1, arr = 1;
    bool scaledRT = false;
    float fx = 1, fy = 1, ox = 0, oy = 0;
    bool isBackbuffer = false;
    ID3D11ShaderResourceView* ownSrv = nullptr;
    ID3D11RenderTargetView* ownRtv = nullptr;
    UINT version = 1;
    Shadow art;
    UINT artVersion = 0;
    int artGen = 0;
    bool artFailed = false;
    UINT snapshotVersion = 0;
    // glyph atlas
    bool isPage = false;
    void* pageObj = nullptr;
    Shadow page;
    std::vector<DWORD> prev;   // last 1x upload
    std::vector<DWORD> hi;     // CPU copy of the hi-res page
    UINT pw = 0, ph = 0;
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
static void FreeTexInfo(TexInfo* t) {
    t->art.Release();
    t->page.Release();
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

static ID3D11Texture2D* MakeTex(UINT w, UINT h, DXGI_FORMAT f, UINT bind) {
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = f;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = bind;
    ID3D11Texture2D* t = nullptr;
    if (FAILED(o_CreateTexture2D(g_dev, &d, nullptr, &t))) return nullptr;
    return t;
}
static bool MakeShadow(Shadow& s, UINT w, UINT h, DXGI_FORMAT f, bool rt) {
    s.Release();
    s.tex = MakeTex(w, h, f, D3D11_BIND_SHADER_RESOURCE | (rt ? D3D11_BIND_RENDER_TARGET : 0));
    if (!s.tex) return false;
    if (FAILED(g_dev->lpVtbl->CreateShaderResourceView(g_dev, (ID3D11Resource*)s.tex, nullptr, &s.srv))) { s.Release(); return false; }
    if (rt && FAILED(g_dev->lpVtbl->CreateRenderTargetView(g_dev, (ID3D11Resource*)s.tex, nullptr, &s.rtv))) { s.Release(); return false; }
    s.w = w; s.h = h;
    return true;
}

// =============================================================================================
// Shaders (compiled in the background, cached on disk)
// =============================================================================================
typedef HRESULT(WINAPI* PFN_D3DCompile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
                                        ID3DBlob**, ID3DBlob**);
static PFN_D3DCompile p_D3DCompile = nullptr;
enum { SH_VS, SH_COPY, SH_ART0, SH_OSD = SH_ART0 + 12 };
static const int kNumShaders = SH_OSD + 1;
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
    const char* entry = idx == SH_VS ? "VS_MAIN" : idx == SH_COPY ? "PS_COPY" : idx == SH_OSD ? "PS_OSD" : "PS_ART";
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
    snprintf(path, sizeof path, "%sShellUpscale_shaders.cache", g_dir);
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
static bool g_gpuReady = false;
static bool EnsureGpuObjects() {
    if (g_gpuReady) return true;
    if (!g_shadersReady) return false;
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
    g_gpuReady = g_linear && g_raster && g_noBlend && g_noDepth && g_cb;
    Log("GPU objects ready: %d", g_gpuReady);
    return g_gpuReady;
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
    if (t->isPage || t->scaledRT || t->artFailed) return false;
    if (t->bind & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_UNORDERED_ACCESS)) return false;
    if (!(t->bind & D3D11_BIND_SHADER_RESOURCE)) return false;
    if (t->mips != 1 || t->arr != 1) return false;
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
    // art bigger than the stage in both directions is already drawn downscaled: no copy needed
    if (t->w > kInternalW && t->h > kInternalH) { t->artFailed = true; return srv; }
    UINT maxDim = t->w > t->h ? t->w : t->h;
    if (maxDim * sc > 8192) sc = 8192.0f / maxDim;
    if ((double)t->w * t->h * sc * sc > 24e6) sc = (float)sqrt(24e6 / ((double)t->w * t->h));
    if (sc < 1.2f) { t->artFailed = true; return srv; }
    UINT pw = (UINT)lroundf(t->w * sc), ph = (UINT)lroundf(t->h * sc);
    if (!t->art.tex || t->art.w != pw || t->art.h != ph) {
        if (!MakeShadow(t->art, pw, ph, (DXGI_FORMAT)t->fmt, true)) { t->artFailed = true; Log("art shadow alloc failed %ux%u", pw, ph); return srv; }
    }
    int ps = SH_ART0 + (g_cfg.artFilter - 1) * 2 + (g_cfg.sharpen > 0 ? 1 : 0);
    float uv[4] = {0, 0, 1, 1};
    D3D11_VIEWPORT vp = {0, 0, (float)pw, (float)ph, 0, 1};
    RunPass(srv, (float)t->w, (float)t->h, uv, t->art.rtv, vp, ps);
    t->artVersion = t->version;
    t->artGen = gen;
    g_artBudget--;
    g_statArt++;
    return t->art.srv;
}

// =============================================================================================
// Native text
//
// Engine facts (TheShell.exe, Artemis Rev.3136, image base 0x140000000, no ASLR):
//   0x140164700  glyph cache: void* (Font* font, GlyphRec* out, uint ch, uint rgb, int a5, int a6)
//                font+0x30 = rasterizer, +0x68 = size, +0x6c = shadow pad, +0x70 = edge (outline) width,
//                +0x74 = style flags. out: q[1] = atlas page object, floats [12..15] = box x, y, w, h (pixels).
//                The box is the FreeType bitmap padded by 2*edge (+shadow); the edge is a square max-filter
//                of the coverage, colour = lerp(edge colour, fill colour, coverage).
//   0x1401688a0  FreeType rasterizer (vtable 0x140374570 slot 4):
//                bool (this, ch, &bits, &left, &yoff, &w, &h, &bpp, &pitch, &advance); false = success.
//                this+0x58 -> size holder (+0x20 FT_Face, +0x28 FT_Size_RequestRec), this+0x68 = ascender.
//   0x1401ea4b0  FT_Request_Size(face, req)
// =============================================================================================
typedef void*(*PFN_GlyphCache)(void*, void*, unsigned, unsigned, int, int);
typedef unsigned char(*PFN_Rast)(void*, unsigned, BYTE**, int*, int*, int*, int*, int*, int*, int*);
typedef int(*PFN_ReqSize)(void*, void*);
static PFN_GlyphCache o_GlyphCache = nullptr;
static PFN_Rast p_Rast = nullptr;
static PFN_ReqSize p_ReqSize = nullptr;
static void* const kRastVtbl = (void*)0x140374570;

struct Bmp { int left = 0, yoff = 0, w = 0, h = 0; std::vector<BYTE> a; };
struct PendingGlyph {
    void* page;
    int bx, by, bw, bh;       // 1x box in the atlas
    int e;                    // 1x edge width
    Bmp b1;                   // 1x coverage, placed at (bx+e, by+e)
    int hx, hy;               // hi-res coverage top-left in page-shadow pixels
    Bmp bh_;                  // hi-res coverage
    int eH;                   // hi-res edge radius
    unsigned rgb;             // engine fill colour (fallback)
};
static std::mutex g_glyphMx;
static std::vector<PendingGlyph> g_pending;                // waiting for their page's next upload
static std::unordered_map<void*, void*> g_pageTex;         // atlas page object -> D3D texture
static int g_statGlyph = 0, g_statGlyphFail = 0;

static bool Rasterize(void* rast, unsigned ch, Bmp& out) {
    BYTE* bits = nullptr;
    int left = 0, yoff = 0, w = 0, h = 0, bpp = 0, pitch = 0, adv = 0;
    if (p_Rast(rast, ch, &bits, &left, &yoff, &w, &h, &bpp, &pitch, &adv)) return false;
    if (bpp != 1 || w <= 0 || h <= 0 || !bits) return false;
    out.left = left; out.yoff = yoff; out.w = w; out.h = h;
    out.a.resize((size_t)w * h);
    int ap = pitch < 0 ? -pitch : pitch;
    for (int y = 0; y < h; y++) memcpy(&out.a[(size_t)y * w], bits + (size_t)y * ap, w);
    return true;
}
// Rasterizes ch at the engine's size and at `scale` times that size with the same FreeType face.
static bool RasterizeBoth(void* rast, unsigned ch, float scale, Bmp& b1, Bmp& bH) {
    if (*(void**)rast != kRastVtbl) return false;
    if (!Rasterize(rast, ch, b1)) return false;   // also makes sure the engine's size is applied
    BYTE* holder = *(BYTE**)((BYTE*)rast + 0x58);
    if (!holder) return false;
    void* face = *(void**)(holder + 0x20);
    if (!face) return false;
    int saved[5], req[5];
    memcpy(saved, holder + 0x28, sizeof saved);
    memcpy(req, saved, sizeof req);
    req[2] = (int)lroundf(saved[2] * scale);
    if (req[1]) req[1] = (int)lroundf(saved[1] * scale);
    bool ok = false;
    if (p_ReqSize(face, req) == 0) ok = Rasterize(rast, ch, bH);
    p_ReqSize(face, saved);
    return ok;
}
static void* h_GlyphCache(void* font, void* rec, unsigned ch, unsigned rgb, int a5, int a6) {
    void* r = o_GlyphCache(font, rec, ch, rgb, a5, a6);
    if (!g_cfg.nativeText || g_textS < 1.01f || !rec) return r;
    ULONG_PTR* q = (ULONG_PTR*)rec;
    float* f = (float*)rec;
    void* page = (void*)q[1];
    if (!page) return r;   // space / no image
    int bx = (int)f[12], by = (int)f[13], bw = (int)f[14], bh = (int)f[15];
    if (bw <= 0 || bh <= 0 || bw > 512 || bh > 512) return r;
    BYTE* fo = (BYTE*)font;
    int e = *(int*)(fo + 0x70), shadowPad = *(int*)(fo + 0x6c);
    BYTE flags = fo[0x74];
    void* rast = *(void**)(fo + 0x30);
    std::lock_guard<std::mutex> lk(g_glyphMx);
    // cache hit? (same page box already queued or done)  -> the box key is enough
    static std::unordered_map<void*, std::unordered_map<UINT64, UINT64>> done;   // page -> box -> glyph id
    UINT64 boxKey = ((UINT64)bx << 48) | ((UINT64)by << 32) | ((UINT64)bw << 16) | (UINT64)bh;
    UINT64 gid = ((UINT64)(ULONG_PTR)font * 31 + ch) * 1000003ull + rgb;
    auto& pd = done[page];
    auto it = pd.find(boxKey);
    if (it != pd.end() && it->second == gid) return r;
    pd[boxKey] = gid;
    PendingGlyph g = {};
    g.page = page; g.bx = bx; g.by = by; g.bw = bw; g.bh = bh; g.e = e; g.rgb = rgb;
    bool native = rast && shadowPad == 0 && !(flags & 0x18) && e >= 0 && e < 32 &&
                  RasterizeBoth(rast, ch, g_textS, g.b1, g.bh_) && g.b1.w + 2 * e == bw && g.b1.h + 2 * e == bh;
    if (native) {
        int asc = *(int*)((BYTE*)rast + 0x68);
        float S = g_textS;
        float ptx = bx + e - g.b1.left, pty = by + e - g.b1.yoff;   // pen position at line top (1x atlas pixels)
        g.hx = (int)lroundf(ptx * S) + g.bh_.left;
        g.hy = (int)lroundf(pty * S + asc * S - asc) + g.bh_.yoff;
        g.eH = (int)lroundf(e * S);
        g_statGlyph++;
    } else {
        g.b1.w = 0;   // box gets the upscaled 1x pixels
        g_statGlyphFail++;
        static int n = 0;
        if (g_cfg.verbose && n++ < 20) Log("glyph U+%04X not rendered natively (box %dx%d edge %d pad %d flags 0x%x)", ch, bw, bh, e, shadowPad, flags);
    }
    g_pending.push_back(std::move(g));
    return r;
}

static inline DWORD Lerp3(DWORD a, DWORD b, int t) {   // t 0..255, a at 0, b at 255 (xRGB)
    DWORD r = 0;
    for (int s = 0; s < 24; s += 8) {
        int ca = (a >> s) & 255, cb = (b >> s) & 255;
        r |= (DWORD)((ca * (255 - t) + cb * t + 127) / 255) << s;
    }
    return r;
}
// Square max filter (the engine's outline) of a w*h coverage buffer, radius r.
static void MaxFilter(std::vector<BYTE>& a, int w, int h, int r) {
    if (r <= 0) return;
    std::vector<BYTE> t(a.size());
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int m = 0;
            for (int k = x - r < 0 ? 0 : x - r, ke = x + r >= w ? w - 1 : x + r; k <= ke; k++) if (a[(size_t)y * w + k] > m) m = a[(size_t)y * w + k];
            t[(size_t)y * w + x] = (BYTE)m;
        }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int m = 0;
            for (int k = y - r < 0 ? 0 : y - r, ke = y + r >= h ? h - 1 : y + r; k <= ke; k++) if (t[(size_t)k * w + x] > m) m = t[(size_t)k * w + x];
            a[(size_t)y * w + x] = (BYTE)m;
        }
}
static int g_verifyLeft = 30;

// The engine uploaded a full 1x atlas page: bring the hi-res copy up to date.
static void UpdatePage(TexInfo* t, const BYTE* data, UINT pitch, std::vector<PendingGlyph>& gl) {
    const int W = (int)t->w, H = (int)t->h;
    const float S = g_textS;
    if (!t->page.tex) {
        t->pw = (UINT)lroundf(W * S); t->ph = (UINT)lroundf(H * S);
        if (!MakeShadow(t->page, t->pw, t->ph, (DXGI_FORMAT)t->fmt, false)) { Log("page shadow alloc failed"); return; }
        t->prev.assign((size_t)W * H, 0);
        t->hi.assign((size_t)t->pw * t->ph, 0);
        VLOG("glyph page %p -> texture %p (hi-res %ux%u)", t->pageObj, t, t->pw, t->ph);
    }
    const int PW = (int)t->pw, PH = (int)t->ph;
    std::vector<BYTE> covered((size_t)W * H, 0);
    for (auto& g : gl)
        if (g.b1.w)
            for (int y = g.by; y < g.by + g.bh && y < H; y++)
                for (int x = g.bx; x < g.bx + g.bw && x < W; x++) covered[(size_t)y * W + x] = 1;
    int dx0 = PW, dy0 = PH, dx1 = 0, dy1 = 0;
    auto dirty = [&](int x0, int y0, int x1, int y1) {
        if (x0 < dx0) dx0 = x0; if (y0 < dy0) dy0 = y0; if (x1 > dx1) dx1 = x1; if (y1 > dy1) dy1 = y1;
    };
    auto px1 = [&](int x, int y) -> DWORD { return ((const DWORD*)(data + (size_t)y * pitch))[x]; };
    // 1) changed 1x pixels that no native glyph covers: bilinear upscale (premultiplied)
    for (int y = 0; y < H; y++) {
        const DWORD* row = (const DWORD*)(data + (size_t)y * pitch);
        DWORD* pr = &t->prev[(size_t)y * W];
        if (!memcmp(row, pr, W * 4)) continue;
        for (int x = 0; x < W; x++) {
            if (row[x] == pr[x] || covered[(size_t)y * W + x]) continue;
            int X0 = (int)lroundf(x * S), X1 = (int)lroundf((x + 1) * S), Y0 = (int)lroundf(y * S), Y1 = (int)lroundf((y + 1) * S);
            for (int Y = Y0; Y < Y1 && Y < PH; Y++)
                for (int X = X0; X < X1 && X < PW; X++) {
                    float sx = (X + 0.5f) / S - 0.5f, sy = (Y + 0.5f) / S - 0.5f;
                    int ix = (int)floorf(sx), iy = (int)floorf(sy);
                    float fx = sx - ix, fy = sy - iy;
                    float acc[4] = {}, aw = 0;
                    for (int k = 0; k < 4; k++) {
                        int xx = ix + (k & 1), yy = iy + (k >> 1);
                        if (xx < 0) xx = 0; if (yy < 0) yy = 0; if (xx >= W) xx = W - 1; if (yy >= H) yy = H - 1;
                        float wgt = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
                        DWORD p = px1(xx, yy);
                        float a = (p >> 24) * wgt;
                        acc[0] += (p & 255) * a; acc[1] += ((p >> 8) & 255) * a; acc[2] += ((p >> 16) & 255) * a;
                        aw += a;
                    }
                    DWORD o = 0;
                    if (aw > 0.5f) {
                        o = ((DWORD)lroundf(fminf(255, aw)) << 24) | ((DWORD)lroundf(acc[2] / aw) << 16) | ((DWORD)lroundf(acc[1] / aw) << 8) |
                            (DWORD)lroundf(acc[0] / aw);
                    }
                    t->hi[(size_t)Y * PW + X] = o;
                }
            dirty(X0, Y0, X1, Y1);
        }
    }
    // 2) native glyphs
    for (auto& g : gl) {
        if (!g.b1.w) continue;
        int e = g.e;
        // expected 1x alpha, used to find the colours and to check the placement
        int bw = g.bw, bh = g.bh;
        std::vector<BYTE> cov1((size_t)bw * bh, 0);
        for (int y = 0; y < g.b1.h; y++)
            for (int x = 0; x < g.b1.w; x++) cov1[(size_t)(y + e) * bw + x + e] = g.b1.a[(size_t)y * g.b1.w + x];
        std::vector<BYTE> a1 = cov1;
        MaxFilter(a1, bw, bh, e);
        DWORD fill = ((g.rgb & 255) << 16) | (g.rgb & 0xFF00) | ((g.rgb >> 16) & 255), edge = 0;
        int bestF = -1, diff = 0, n = 0;
        bool gotEdge = false;
        for (int y = 0; y < bh; y++)
            for (int x = 0; x < bw; x++) {
                int X = g.bx + x, Y = g.by + y;
                if (X >= W || Y >= H) continue;
                DWORD p = px1(X, Y);
                int c = cov1[(size_t)y * bw + x];
                if (c > bestF) { bestF = c; fill = p & 0xFFFFFF; }
                if (!gotEdge && e > 0 && c == 0 && a1[(size_t)y * bw + x] == 255 && (p >> 24) == 255) { edge = p & 0xFFFFFF; gotEdge = true; }
                diff += abs((int)(p >> 24) - a1[(size_t)y * bw + x]);
                n++;
            }
        float md = n ? (float)diff / n : 99;
        if (g_verifyLeft > 0) { g_verifyLeft--; VLOG("glyph verify box %d,%d %dx%d edge %d: mean |alpha diff| %.2f fill %06lx edge %06lx", g.bx, g.by, bw, bh, e, md, fill, edge); }
        int X0 = (int)lroundf(g.bx * S), Y0 = (int)lroundf(g.by * S), X1 = (int)lroundf((g.bx + bw) * S), Y1 = (int)lroundf((g.by + bh) * S);
        if (X1 > PW) X1 = PW; if (Y1 > PH) Y1 = PH;
        int rw = X1 - X0, rh = Y1 - Y0;
        if (rw <= 0 || rh <= 0) continue;
        if (md > 24) {   // placement doesn't match what the engine drew: use the upscaled 1x box instead
            g_statGlyphFail++;
            for (int y = g.by; y < g.by + bh && y < H; y++)
                for (int x = g.bx; x < g.bx + bw && x < W; x++) {
                    DWORD p = px1(x, y);
                    for (int Y = (int)lroundf(y * S); Y < (int)lroundf((y + 1) * S) && Y < PH; Y++)
                        for (int X = (int)lroundf(x * S); X < (int)lroundf((x + 1) * S) && X < PW; X++) t->hi[(size_t)Y * PW + X] = p;
                }
            dirty(X0, Y0, X1, Y1);
            continue;
        }
        std::vector<BYTE> cov((size_t)rw * rh, 0);
        for (int y = 0; y < g.bh_.h; y++) {
            int Y = g.hy + y - Y0;
            if (Y < 0 || Y >= rh) continue;
            for (int x = 0; x < g.bh_.w; x++) {
                int X = g.hx + x - X0;
                if (X < 0 || X >= rw) continue;
                cov[(size_t)Y * rw + X] = g.bh_.a[(size_t)y * g.bh_.w + x];
            }
        }
        std::vector<BYTE> al = cov;
        if (e > 0) MaxFilter(al, rw, rh, g.eH);
        for (int y = 0; y < rh; y++)
            for (int x = 0; x < rw; x++) {
                int c = cov[(size_t)y * rw + x], a = al[(size_t)y * rw + x];
                DWORD rgb = e > 0 ? Lerp3(edge, fill, c) : fill;
                t->hi[(size_t)(Y0 + y) * PW + X0 + x] = a ? ((DWORD)a << 24) | rgb : 0;
            }
        dirty(X0, Y0, X1, Y1);
    }
    for (int y = 0; y < H; y++) memcpy(&t->prev[(size_t)y * W], data + (size_t)y * pitch, W * 4);
    if (dx1 > dx0 && dy1 > dy0) {
        D3D11_BOX box = {(UINT)dx0, (UINT)dy0, 0, (UINT)dx1, (UINT)dy1, 1};
        g_real->lpVtbl->UpdateSubresource(g_real, (ID3D11Resource*)t->page.tex, 0, &box, &t->hi[(size_t)dy0 * PW + dx0], PW * 4, 0);
    }
}
// Full upload of a 512x512 texture: is it a glyph page, and which pending glyphs belong to it?
static void OnFullUpload(TexInfo* t, void* res, const void* data, UINT pitch) {
    if (!g_cfg.nativeText || g_textS < 1.01f || !data) return;
    if (t->w != 512 || t->h != 512 || t->fmt != DXGI_FORMAT_B8G8R8A8_UNORM) {
        static int n = 0;
        if (g_cfg.verbose && n < 40 && t->w <= 2048 && t->h <= 2048 && (t->w == t->h)) { n++; Log("full upload %ux%u fmt %u (not a glyph page size)", t->w, t->h, t->fmt); }
        return;
    }
    std::vector<PendingGlyph> mine;
    {
        std::lock_guard<std::mutex> lk(g_glyphMx);
        if (!t->isPage) {
            // find a page object whose pending glyph matches these pixels
            for (auto& g : g_pending) {
                if (g_pageTex.count(g.page)) continue;
                if (g.bx + g.bw > 512 || g.by + g.bh > 512) continue;
                int nz = 0;
                for (int y = g.by; y < g.by + g.bh; y++)
                    for (int x = g.bx; x < g.bx + g.bw; x++) nz += (((const DWORD*)((const BYTE*)data + (size_t)y * pitch))[x] >> 24) != 0;
                if (nz < (g.bw * g.bh) / 8) continue;
                if (g.b1.w) {   // check the coverage peak sits where expected
                    int bestI = 0, best = -1;
                    for (size_t i = 0; i < g.b1.a.size(); i++) if (g.b1.a[i] > best) { best = g.b1.a[i]; bestI = (int)i; }
                    int X = g.bx + g.e + bestI % g.b1.w, Y = g.by + g.e + bestI / g.b1.w;
                    if ((((const DWORD*)((const BYTE*)data + (size_t)Y * pitch))[X] >> 24) < 128) continue;
                }
                for (auto& kv : g_pageTex) if (kv.second == res) { g_pageTex.erase(kv.first); break; }
                g_pageTex[g.page] = res;
                t->isPage = true;
                t->pageObj = g.page;
                t->art.Release();
                VLOG("texture %p is glyph page %p", res, g.page);
                break;
            }
            if (!t->isPage) { VLOG("512x512 upload %p matched no pending glyph (%u pending)", res, (unsigned)g_pending.size()); return; }
        }
        for (size_t i = 0; i < g_pending.size();) {
            auto itp = g_pageTex.find(g_pending[i].page);
            if (itp != g_pageTex.end() && itp->second == res) {
                mine.push_back(std::move(g_pending[i]));
                g_pending[i] = std::move(g_pending.back());
                g_pending.pop_back();
            } else i++;
        }
        if (g_pending.size() > 20000) g_pending.clear();   // pages that never got uploaded
    }
    UpdatePage(t, (const BYTE*)data, pitch, mine);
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
            if (kv.second->art.tex == (void*)r) { snprintf(b, sizeof b, "ART(%ux%u)", kv.second->w, kv.second->h); return b; }
            if (kv.second->page.tex == (void*)r) { snprintf(b, sizeof b, "PAGE(%ux%u)", kv.second->w, kv.second->h); return b; }
        }
        snprintf(b, sizeof b, "?%p", r);
        return b;
    }
    snprintf(b, sizeof b, "%ux%u%s%s%s#%llu", t->w, t->h, t->scaledRT ? "*S" : "", t->isBackbuffer ? "BB" : "", t->isPage ? "pg" : "",
             (unsigned long long)t->id);
    return b;
}
static void TraceDraw(const char* what, UINT n) {
    if (!g_trace) return;
    ID3D11RenderTargetView* rt = nullptr;
    ID3D11DepthStencilView* ds = nullptr;
    g_real->lpVtbl->OMGetRenderTargets(g_real, 1, &rt, &ds);
    ID3D11ShaderResourceView* srv[3] = {};
    g_real->lpVtbl->PSGetShaderResources(g_real, 0, 3, srv);
    D3D11_VIEWPORT vp = {}; UINT nvp = 1;
    g_real->lpVtbl->RSGetViewports(g_real, &nvp, &vp);
    Log("  %s %u rt=%s vp=%.0f,%.0f %.0fx%.0f t0=%s t1=%s t2=%s", what, n, DescView(rt).c_str(), vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height,
        DescView(srv[0]).c_str(), DescView(srv[1]).c_str(), DescView(srv[2]).c_str());
    if (rt) rt->lpVtbl->Release(rt);
    if (ds) ds->lpVtbl->Release(ds);
    for (auto v : srv) if (v) v->lpVtbl->Release(v);
}
static void STDMETHODCALLTYPE W_Draw(ID3D11DeviceContext4* This, UINT n, UINT s) { TraceDraw("Draw", n); g_real->lpVtbl->Draw(g_real, n, s); }
static void STDMETHODCALLTYPE W_DrawIndexed(ID3D11DeviceContext4* This, UINT n, UINT s, INT b) { TraceDraw("DrawIndexed", n); g_real->lpVtbl->DrawIndexed(g_real, n, s, b); }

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
    if (t->isPage) return (g_cfg.nativeText && t->page.srv && g_curScaled) ? t->page.srv : srv;
    if (!g_curScaled) return srv;
    return ArtShadowFor(t, srv);
}
static void STDMETHODCALLTYPE W_PSSetShaderResources(ID3D11DeviceContext4* This, UINT start, UINT n, ID3D11ShaderResourceView* const* v) {
    ID3D11ShaderResourceView* out[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];
    if (n > D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT) n = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
    for (UINT i = 0; i < n; i++) {
        out[i] = v ? v[i] : nullptr;
        if (start + i < 16) g_logSrv[start + i] = out[i];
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
static void Touch(void* res) {
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    if (TexInfo* t = FindTex(res)) t->version++;
}
static void STDMETHODCALLTYPE W_UpdateSubresource(ID3D11DeviceContext4* This, ID3D11Resource* r, UINT sub, const D3D11_BOX* box, const void* data, UINT rp, UINT dp) {
    g_real->lpVtbl->UpdateSubresource(g_real, r, sub, box, data, rp, dp);
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    TexInfo* t = FindTex(r);
    if (!t) return;
    t->version++;
    if (!box && sub == 0) OnFullUpload(t, r, data, rp);
}
static void STDMETHODCALLTYPE W_UpdateSubresource1(ID3D11DeviceContext4* This, ID3D11Resource* r, UINT sub, const D3D11_BOX* box, const void* data, UINT rp,
                                                    UINT dp, UINT flags) {
    g_real->lpVtbl->UpdateSubresource1(g_real, r, sub, box, data, rp, dp, flags);
    Touch(r);
}
static HRESULT STDMETHODCALLTYPE W_Map(ID3D11DeviceContext4* This, ID3D11Resource* r, UINT sub, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE* m) {
    HRESULT hr = g_real->lpVtbl->Map(g_real, r, sub, type, flags, m);
    if (SUCCEEDED(hr) && type != D3D11_MAP_READ) Touch(r);
    return hr;
}
static void STDMETHODCALLTYPE W_Unmap(ID3D11DeviceContext4* This, ID3D11Resource* r, UINT sub) {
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
static void(STDMETHODCALLTYPE* o_TexGetDesc)(ID3D11Texture2D*, D3D11_TEXTURE2D_DESC*);
static void STDMETHODCALLTYPE h_TexGetDesc(ID3D11Texture2D* t, D3D11_TEXTURE2D_DESC* d) {
    o_TexGetDesc(t, d);
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    TexInfo* i = FindTex(t);
    if (i && i->scaledRT) { d->Width = i->w; d->Height = i->h; }
}
static HRESULT STDMETHODCALLTYPE h_CreateTexture2D(ID3D11Device* d, const D3D11_TEXTURE2D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture2D** out) {
    if (!desc || !out) return o_CreateTexture2D(d, desc, init, out);
    D3D11_TEXTURE2D_DESC nd = *desc;
    // render targets are enlarged by the screen scale (not the compute/UAV target of the engine's NIS upscaler)
    bool scale = g_cfg.renderScale && g_S > 1.01f && (desc->BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL)) &&
                 !(desc->BindFlags & D3D11_BIND_UNORDERED_ACCESS) && desc->SampleDesc.Count == 1 && !init && desc->Width >= 16 &&
                 desc->Height >= 16 && desc->ArraySize == 1 && desc->MipLevels <= 1;
    if (scale) {
        UINT mx = desc->Width > desc->Height ? desc->Width : desc->Height;
        float f = g_S;
        if (mx > kInternalW) f = fmaxf(1.0f, g_S * kInternalW / mx);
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
    OnSkipTexture(desc);
    auto info = std::make_unique<TexInfo>();
    info->id = g_nextId++;
    info->w = desc->Width; info->h = desc->Height; info->fmt = desc->Format; info->bind = desc->BindFlags;
    info->usage = desc->Usage; info->mips = desc->MipLevels ? desc->MipLevels : 1; info->arr = desc->ArraySize;
    if (scale) {
        info->scaledRT = true;
        info->fx = (float)nd.Width / desc->Width;
        info->fy = (float)nd.Height / desc->Height;
        VLOG("render target %ux%u created at %ux%u", desc->Width, desc->Height, nd.Width, nd.Height);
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

static void ComputeScale() {
    g_bbScale = fminf((float)g_physW / g_logW, (float)g_physH / g_logH);
    g_bbOffX = fmaxf(0.0f, floorf((g_physW - g_logW * g_bbScale) * 0.5f + 0.01f));
    g_bbOffY = fmaxf(0.0f, floorf((g_physH - g_logH * g_bbScale) * 0.5f + 0.01f));
    float s = fminf((float)g_physW / kInternalW, (float)g_physH / kInternalH);
    g_S = g_cfg.renderScale ? s : 1.0f;
    if (g_textS == 0 && g_S > 1.01f) g_textS = g_S;
    Log("back buffer: game %ux%u, real %ux%u (x%.3f, offset %.0f,%.0f); internal scale x%.3f", g_logW, g_logH, g_physW, g_physH, g_bbScale, g_bbOffX,
        g_bbOffY, g_S);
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
    info->scaledRT = d.Width != g_logW || d.Height != g_logH;
    info->fx = info->fy = g_bbScale; info->ox = g_bbOffX; info->oy = g_bbOffY;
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

// =============================================================================================
// Intro skip: the engine clock runs fast from start-up until the title menu's images load
// (logos: timed waits in script/brandlogo.ast, all stage-sized, until ~38 s; then system/ui/title.lua
// fades the menu in over 7.6 s (12 s on the second title), input locked until done).
// =============================================================================================
static CRITICAL_SECTION g_timeCs;
static double g_warp = 1.0;
static LONGLONG g_qpcFreq = 1, g_realBase = 0, g_virtBase = 0, g_lastVirt = 0;
static bool g_warpUsed = false;
static bool g_skipping = false;
static DWORD g_skipStart = 0;
static LONGLONG g_bootVirt = 0;
static LONGLONG VirtQpc(LONGLONG* realOut = nullptr) {
    LARGE_INTEGER r;
    QueryPerformanceCounter(&r);
    if (realOut) *realOut = r.QuadPart;
    if (!g_warpUsed) return r.QuadPart;
    EnterCriticalSection(&g_timeCs);
    LONGLONG v = g_virtBase + (LONGLONG)((r.QuadPart - g_realBase) * g_warp);
    if (v < g_lastVirt) v = g_lastVirt;
    g_lastVirt = v;
    LeaveCriticalSection(&g_timeCs);
    return v;
}
static void SetWarp(double f) {
    LARGE_INTEGER r;
    QueryPerformanceCounter(&r);
    EnterCriticalSection(&g_timeCs);
    LONGLONG v = g_warpUsed ? g_virtBase + (LONGLONG)((r.QuadPart - g_realBase) * g_warp) : r.QuadPart;
    if (v < g_lastVirt) v = g_lastVirt;
    g_virtBase = v; g_realBase = r.QuadPart; g_warp = f; g_warpUsed = true;
    LeaveCriticalSection(&g_timeCs);
}
static LONGLONG OffsetMs() {
    if (!g_warpUsed) return 0;
    LONGLONG real;
    LONGLONG v = VirtQpc(&real);
    return (v - real) * 1000 / g_qpcFreq;
}
static BOOL WINAPI h_QueryPerformanceCounter(LARGE_INTEGER* p) { p->QuadPart = VirtQpc(); return TRUE; }
static DWORD WINAPI h_GetTickCount() { return GetTickCount() + (DWORD)OffsetMs(); }
static DWORD WINAPI h_timeGetTime() { return timeGetTime() + (DWORD)OffsetMs(); }
static void StopSkip(const char* why) {
    if (!g_skipping) return;
    g_skipping = false;
    SetWarp(1.0);
    DWORD took = GetTickCount() - g_skipStart;
    Log("intro fast-forward stopped: %s (%lu ms)", why, took);
}
static void StartIntroSkip() {
    if (!g_cfg.skipIntro || g_skipping || g_skipStart) return;
    g_skipStart = GetTickCount();
    if (GetAsyncKeyState(VK_SHIFT) < 0) { Log("Shift held: watching the intro"); return; }
    g_bootVirt = VirtQpc();
    g_skipping = true;
    SetWarp(25.0);
    Log("intro skip: fast-forwarding the logos");
}
static void OnSkipTexture(const D3D11_TEXTURE2D_DESC* d);

// Hotkeys come from the game window's own key messages.
static std::atomic<unsigned> g_keyQueue{0}, g_keyShift{0};
static void OnGameKeyMessage(const MSG* m) {
    if (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN) return;
    if (m->lParam & (1 << 30)) return;
    int act = -1;
    for (int i = 0; i < 5; i++) if ((int)m->wParam == g_cfg.keys[i]) { act = i; break; }
    if (act < 0) return;
    unsigned bit = 1u << act;
    if (GetKeyState(VK_SHIFT) < 0) g_keyShift |= bit; else g_keyShift &= ~bit;
    g_keyQueue |= bit;
}
static bool g_keyShiftNow = false;
enum { K_FILTER, K_SHARPEN, K_COMPARE, K_OSD, K_TRACE };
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
    if (KeyPressed(K_OSD)) {
        g_cfg.osd = !g_cfg.osd;
        IniPut("OSD", g_cfg.osd);
        OsdShow(g_cfg.osd ? L"On-screen messages: on" : L"On-screen messages: off", 1800, true);
    }
}
static DWORD g_statT = 0;
static const double kTitleMinT = 30.0, kTitleFadeT = 14.0, kSkipCapT = 70.0;   // game seconds
static volatile double g_titleAt = 0;
static void OnSkipTexture(const D3D11_TEXTURE2D_DESC* d) {
    if (!g_skipping) return;
    double el = (double)(VirtQpc() - g_bootVirt) / g_qpcFreq;
    VLOG("skip: texture %ux%u bind 0x%x at %.2f s game time", d->Width, d->Height, d->BindFlags, el);
    // Boot loads UI parts in the first ~5 s; then only stage-sized logo screens until the title (~38 s).
    if (el < kTitleMinT || g_titleAt > 0 || (d->BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL))) return;
    if ((d->Width == kInternalW && d->Height == kInternalH) || (d->Width == 512 && d->Height == 512)) return;
    g_titleAt = el;
    Log("intro skip: title images loading (%ux%u at %.1f s game time)", d->Width, d->Height, el);
}
static void SkipTick() {   // on Present: stop once the title menu has faded in
    if (!g_skipping) return;
    double el = (double)(VirtQpc() - g_bootVirt) / g_qpcFreq;
    if (GetTickCount() - g_skipStart > 10000) { StopSkip("time limit"); return; }
    if (el > kSkipCapT) { StopSkip("game time cap"); return; }
    if (g_titleAt > 0 && el >= g_titleAt + kTitleFadeT) {
        DWORD took = GetTickCount() - g_skipStart;
        StopSkip("title menu ready");
        wchar_t b[100];
        swprintf(b, 100, L"Intro skipped (%.1f s)  \x00B7  hold Shift at launch to watch it", took / 1000.0);
        OsdShow(b, 3000);
    }
}
static HRESULT STDMETHODCALLTYPE h_Present(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (g_trace) Log("=== Present");
    if (g_skipping) { sync = 0; SkipTick(); }
    DrawOsd(sc);
    HRESULT hr = o_Present(sc, sync, flags);
    static bool tracing = false;
    if (tracing) { g_trace = false; tracing = false; }
    if (g_trace) tracing = true;
    if (g_frame == 0 && !g_skipping) { OsdShow(L"ShellUpscale active  \x00B7  Home upscaler, End sharpen, Insert compare, Delete messages", 4000); }
    g_frame++;
    g_bbClearedThisFrame = false;
    g_artBudget = 24;
    Hotkeys();
    {
        std::vector<DeadTex> dead;
        { std::lock_guard<std::mutex> ld(g_deadMx); dead.swap(g_dead); }
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        for (auto& d : dead) {
            auto it = g_tex.find(d.key);
            if (it != g_tex.end() && it->second->id == d.id) {
                if (it->second->isPage) {
                    std::lock_guard<std::mutex> lg(g_glyphMx);
                    g_pageTex.erase(it->second->pageObj);
                }
                FreeTexInfo(it->second.get());
                g_tex.erase(it);
            }
        }
    }
    if (g_cfg.verbose && g_gameWnd) {
        static RECT last = {};
        RECT wr; GetWindowRect(g_gameWnd, &wr);
        if (memcmp(&wr, &last, sizeof wr)) { last = wr; Log("window rect now %ld,%ld - %ld,%ld (frame %d)", wr.left, wr.top, wr.right, wr.bottom, g_frame); }
    }
    if (g_cfg.verbose && GetTickCount() - g_statT > 5000) {
        g_statT = GetTickCount();
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        size_t shadows = 0, pages = 0;
        for (auto& kv : g_tex) { shadows += kv.second->art.tex != nullptr; pages += kv.second->page.tex != nullptr; }
        Log("frame %d: textures %u, art copies %u (made %d), glyph pages %u, glyphs native %d / fallback %d, pending %u", g_frame, (unsigned)g_tex.size(),
            (unsigned)shadows, g_statArt, (unsigned)pages, g_statGlyph, g_statGlyphFail, (unsigned)g_pending.size());
        std::lock_guard<std::mutex> lg(g_glyphMx);
        std::unordered_map<void*, int> byPage;
        for (auto& g : g_pending) byPage[g.page]++;
        for (auto& kv : byPage) {
            auto it = g_pageTex.find(kv.first);
            Log("  pending page %p: %d glyphs, texture %p", kv.first, kv.second, it == g_pageTex.end() ? nullptr : it->second);
        }
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE h_ResizeBuffers(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl) {
    bool bl = g_cfg.borderless && g_gameWnd;
    // in borderless mode the engine keeps its stage size; ignore requests for the real window size
    if (w && h && !(bl && w == g_physW && h == g_physH)) { g_logW = w; g_logH = h; }
    UINT pw = w, ph = h;
    if (bl) { pw = g_monRect.right - g_monRect.left; ph = g_monRect.bottom - g_monRect.top; }
    {
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        for (auto it = g_tex.begin(); it != g_tex.end();)
            if (it->second->isBackbuffer) { FreeTexInfo(it->second.get()); it = g_tex.erase(it); } else ++it;
    }
    if (g_bbRtv) { g_bbRtv->lpVtbl->Release(g_bbRtv); g_bbRtv = nullptr; }
    HRESULT hr = o_ResizeBuffers(sc, n, pw, ph, f, fl);
    Log("ResizeBuffers game %ux%u -> %ux%u hr=0x%lx", w, h, pw, ph, hr);
    if (SUCCEEDED(hr)) {
        DXGI_SWAP_CHAIN_DESC d;
        o_SCGetDesc(sc, &d);
        g_physW = d.BufferDesc.Width; g_physH = d.BufferDesc.Height;
        if (!g_logW || !g_logH) { g_logW = g_physW; g_logH = g_physH; }
        float oldS = g_S;
        ComputeScale();
        g_S = oldS ? oldS : g_S;
        RegisterBackbuffer(sc);
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE h_SetFullscreen(IDXGISwapChain* sc, BOOL fs, IDXGIOutput* o) {
    if (fs && g_cfg.borderless && g_cfg.blockExclusive) { Log("exclusive fullscreen request ignored (borderless)"); return S_OK; }
    return o_SetFullscreen(sc, fs, o);
}
static HRESULT STDMETHODCALLTYPE h_ResizeTarget(IDXGISwapChain* sc, const DXGI_MODE_DESC* m) {
    if (g_cfg.borderless && g_gameWnd) return S_OK;
    return o_ResizeTarget(sc, m);
}
static HRESULT STDMETHODCALLTYPE h_SCGetDesc(IDXGISwapChain* sc, DXGI_SWAP_CHAIN_DESC* d) {
    HRESULT hr = o_SCGetDesc(sc, d);
    if (SUCCEEDED(hr) && d && sc == g_swap && g_logW) { d->BufferDesc.Width = g_logW; d->BufferDesc.Height = g_logH; }
    return hr;
}
static HRESULT STDMETHODCALLTYPE h_FactCreateSC(IDXGIFactory* f, IUnknown* dev, DXGI_SWAP_CHAIN_DESC* d, IDXGISwapChain** out) {
    DXGI_SWAP_CHAIN_DESC nd = *d;
    g_logW = d->BufferDesc.Width; g_logH = d->BufferDesc.Height;
    if (g_cfg.borderless && g_gameWnd && d->OutputWindow == g_gameWnd) {
        nd.BufferDesc.Width = g_monRect.right - g_monRect.left;
        nd.BufferDesc.Height = g_monRect.bottom - g_monRect.top;
        nd.Windowed = TRUE;
    }
    Log("CreateSwapChain: game %ux%u windowed=%d -> %ux%u", d->BufferDesc.Width, d->BufferDesc.Height, d->Windowed, nd.BufferDesc.Width, nd.BufferDesc.Height);
    HRESULT hr = o_FactCreateSC(f, dev, &nd, out);
    if (FAILED(hr) || !out || !*out) { Log("CreateSwapChain failed 0x%lx", hr); return hr; }
    IDXGISwapChain* sc = *out;
    g_swap = sc;
    DXGI_SWAP_CHAIN_DESC real;
    sc->lpVtbl->GetDesc(sc, &real);
    g_physW = real.BufferDesc.Width; g_physH = real.BufferDesc.Height;
    if (!g_logW || !g_logH) { g_logW = g_physW; g_logH = g_physH; }
    ComputeScale();
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, Present), (void*)h_Present, &o_Present);
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, ResizeBuffers), (void*)h_ResizeBuffers, &o_ResizeBuffers);
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, SetFullscreenState), (void*)h_SetFullscreen, &o_SetFullscreen);
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, ResizeTarget), (void*)h_ResizeTarget, &o_ResizeTarget);
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, GetDesc), (void*)h_SCGetDesc, &o_SCGetDesc);
    RegisterBackbuffer(sc);
    StartIntroSkip();
    if (g_cfg.borderless) f->lpVtbl->MakeWindowAssociation(f, nd.OutputWindow, DXGI_MWA_NO_ALT_ENTER);
    return hr;
}
static void HookDevice(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    g_dev = dev;
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateTexture2D), (void*)h_CreateTexture2D, &o_CreateTexture2D);
    o_CreateDeferred = dev->lpVtbl->CreateDeferredContext;
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, GetImmediateContext), (void*)h_GetImmediateContext, &o_GetImmediateContext);
    void* d3 = nullptr;
    if (SUCCEEDED(dev->lpVtbl->QueryInterface(dev, IID_ID3D11Device3, &d3)) && d3) {
        PatchSlot(d3, VT_OFF(ID3D11Device3Vtbl, GetImmediateContext1), (void*)h_GetImmediateContext1, &o_GetImmediateContext1);
        PatchSlot(d3, VT_OFF(ID3D11Device3Vtbl, GetImmediateContext2), (void*)h_GetImmediateContext2, &o_GetImmediateContext2);
        PatchSlot(d3, VT_OFF(ID3D11Device3Vtbl, GetImmediateContext3), (void*)h_GetImmediateContext3, &o_GetImmediateContext3);
        ((IUnknown*)d3)->lpVtbl->Release((IUnknown*)d3);
    }
    if (ctx) SetupWrapper(ctx);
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
    bool game = caller && caller == GetModuleHandleA(nullptr);
    ID3D11DeviceContext* localCtx = nullptr;
    ID3D11DeviceContext** pc = ctx ? ctx : (game ? &localCtx : nullptr);
    HRESULT hr = real(a, t, sw, flags, fl, nfl, sdk, dev, outFl, pc);
    if (game && SUCCEEDED(hr) && dev && *dev && !g_dev) {
        Log("game device created (flags 0x%x, feature level 0x%x)", flags, outFl ? *outFl : 0);
        HookDevice(*dev, pc ? *pc : nullptr);
        if (ctx && *ctx) *ctx = WrapCtx(*ctx);
    }
    if (localCtx) localCtx->lpVtbl->Release(localCtx);
    return hr;
}
extern "C" HRESULT WINAPI D3D11CreateDeviceAndSwapChain(IDXGIAdapter* a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags, const D3D_FEATURE_LEVEL* fl, UINT nfl,
                                                        UINT sdk, const DXGI_SWAP_CHAIN_DESC* sd, IDXGISwapChain** sc, ID3D11Device** dev,
                                                        D3D_FEATURE_LEVEL* outFl, ID3D11DeviceContext** ctx) {
    auto real = (PFN_CreateDeviceAndSwapChain)GetProcAddress(RealD3D11(), "D3D11CreateDeviceAndSwapChain");
    return real(a, t, sw, flags, fl, nfl, sdk, sd, sc, dev, outFl, ctx);
}

// =============================================================================================
// Window: borderless + a virtual desktop in stage coordinates for the engine.
// The engine sees a 1280x720 client area at screen position 0,0; the cursor is reported in it.
// =============================================================================================
static bool Borderless() { return g_cfg.borderless && g_gameWnd && g_logW; }
static void PhysToLogical(LONG& x, LONG& y) {   // physical client pixels -> stage
    x = (LONG)floorf((x - g_bbOffX) / g_bbScale);
    y = (LONG)floorf((y - g_bbOffY) / g_bbScale);
}
static void FixStyle(DWORD& style, DWORD& ex) {
    style = (style & ~(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_SYSMENU)) | WS_POPUP;
    ex &= ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME);
}
static WNDPROC g_engineProc = nullptr;   // the engine's window procedure (we sit in front of it)
static LRESULT CALLBACK ModWndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_skipping && (msg == WM_KEYDOWN || msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN)) StopSkip("user input");
    if (hw == g_gameWnd && g_cfg.borderless) {
        if (msg == WM_WINDOWPOSCHANGING && lp) {
            WINDOWPOS* p = (WINDOWPOS*)lp;
            if (!(p->flags & SWP_NOMOVE) || !(p->flags & SWP_NOSIZE)) {
                if (!(p->flags & SWP_NOMOVE) && (p->x != g_monRect.left || p->y != g_monRect.top)) VLOG("window move to %d,%d blocked", p->x, p->y);
                p->x = g_monRect.left; p->y = g_monRect.top;
                p->cx = g_monRect.right - g_monRect.left; p->cy = g_monRect.bottom - g_monRect.top;
                p->flags &= ~(SWP_NOMOVE | SWP_NOSIZE);
            }
        }
        if (msg == WM_SIZE && g_logW && wp != SIZE_MINIMIZED) lp = MAKELPARAM(g_logW, g_logH);
    }
    return g_engineProc ? CallWindowProcA(g_engineProc, hw, msg, wp, lp) : DefWindowProcA(hw, msg, wp, lp);
}
static decltype(&CreateWindowExW) o_CreateWindowExW;
static HWND WINAPI h_CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR name, DWORD style, int x, int y, int w, int h, HWND parent, HMENU m, HINSTANCE i, LPVOID lp) {
    bool top = !parent && (style & WS_CAPTION) == WS_CAPTION && !g_gameWnd && cls && !IS_INTRESOURCE(cls) && !wcscmp(cls, L"Artemis");
    if (top && g_cfg.borderless) {
        typedef BOOL(WINAPI * PFN)(HANDLE);
        if (auto p = (PFN)GetProcAddress(GetModuleHandleA("user32.dll"), "SetThreadDpiAwarenessContext")) p((HANDLE)-4);
        g_monRect = PickMonitor();
        FixStyle(style, ex);
        x = g_monRect.left; y = g_monRect.top;
        w = g_monRect.right - g_monRect.left; h = g_monRect.bottom - g_monRect.top;
    }
    HWND r = o_CreateWindowExW(ex, cls, name, style, x, y, w, h, parent, m, i, lp);
    if (top) {
        g_gameWnd = r;
        if (g_cfg.borderless) {   // the engine's stage size, until the swap chain says otherwise
            g_logW = kInternalW; g_logH = kInternalH;
            g_physW = w; g_physH = h;
            g_bbScale = fminf((float)w / kInternalW, (float)h / kInternalH);
            g_bbOffX = fmaxf(0.0f, floorf((w - kInternalW * g_bbScale) * 0.5f + 0.01f));
            g_bbOffY = fmaxf(0.0f, floorf((h - kInternalH * g_bbScale) * 0.5f + 0.01f));
        }
        Log("game window %p: %s %d,%d %dx%d", r, g_cfg.borderless ? "borderless" : "windowed", x, y, w, h);
        if (r && g_cfg.borderless) g_engineProc = (WNDPROC)SetWindowLongPtrA(r, GWLP_WNDPROC, (LONG_PTR)ModWndProc);
    }
    return r;
}
static decltype(&SetWindowPos) o_SetWindowPos;
static BOOL WINAPI h_SetWindowPos(HWND hw, HWND after, int x, int y, int w, int h, UINT f) {
    if (hw == g_gameWnd) VLOG("SetWindowPos %d,%d %dx%d flags 0x%x", x, y, w, h, f);
    if (hw == g_gameWnd && Borderless()) {
        x = g_monRect.left; y = g_monRect.top;
        w = g_monRect.right - g_monRect.left; h = g_monRect.bottom - g_monRect.top;
        f &= ~(SWP_NOMOVE | SWP_NOSIZE);
    }
    return o_SetWindowPos(hw, after, x, y, w, h, f);
}
static decltype(&MoveWindow) o_MoveWindow;
static BOOL WINAPI h_MoveWindow(HWND hw, int x, int y, int w, int h, BOOL rp) {
    if (hw == g_gameWnd) VLOG("MoveWindow %d,%d %dx%d", x, y, w, h);
    if (hw == g_gameWnd && Borderless()) {
        x = g_monRect.left; y = g_monRect.top;
        w = g_monRect.right - g_monRect.left; h = g_monRect.bottom - g_monRect.top;
    }
    return o_MoveWindow(hw, x, y, w, h, rp);
}
static decltype(&SetWindowLongPtrA) o_SetWindowLongPtrA;
static LONG_PTR WINAPI h_SetWindowLongPtrA(HWND hw, int idx, LONG_PTR v) {
    if (hw == g_gameWnd && idx != GWLP_WNDPROC && idx != GWLP_USERDATA) VLOG("SetWindowLongPtr %d 0x%llx", idx, (unsigned long long)v);
    if (hw == g_gameWnd && idx == GWLP_WNDPROC && g_engineProc && v) {   // keep our procedure in front
        LONG_PTR old = (LONG_PTR)g_engineProc;
        g_engineProc = (WNDPROC)v;
        VLOG("engine replaced its window procedure");
        return old;
    }
    if (hw == g_gameWnd && g_cfg.borderless && (idx == GWL_STYLE || idx == GWL_EXSTYLE)) {
        DWORD s = (DWORD)v, e = (DWORD)v;
        if (idx == GWL_STYLE) { FixStyle(s, e); v = s; }
        else v = (LONG_PTR)(((DWORD)v) & ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME | WS_EX_TOPMOST));
    }
    return o_SetWindowLongPtrA(hw, idx, v);
}
static decltype(&SetWindowLongA) o_SetWindowLongA;
static LONG WINAPI h_SetWindowLongA(HWND hw, int idx, LONG v) {
    if (hw == g_gameWnd && g_cfg.borderless && idx == GWL_STYLE) { DWORD s = (DWORD)v, e = 0; FixStyle(s, e); v = (LONG)s; }
    return o_SetWindowLongA(hw, idx, v);
}
// The movie player (DirectShow EVR / VMR9, fn 0x14015aaf0) passes GetClientRect straight to SetVideoPosition as the
// destination rect; it draws into the real window, so that one caller must see the real client size.
static void* g_videoRectRet = nullptr;   // return address of that GetClientRect call, if this build matches
static decltype(&GetClientRect) o_GetClientRect;
static BOOL WINAPI h_GetClientRect(HWND hw, LPRECT r) {
    BOOL b = o_GetClientRect(hw, r);
    if (b && hw == g_gameWnd && Borderless() && __builtin_return_address(0) != g_videoRectRet) {
        r->left = r->top = 0; r->right = g_logW; r->bottom = g_logH;
    }
    return b;
}
static decltype(&GetWindowRect) o_GetWindowRect;
static BOOL WINAPI h_GetWindowRect(HWND hw, LPRECT r) {
    BOOL b = o_GetWindowRect(hw, r);
    if (b && hw == g_gameWnd && Borderless()) *r = RECT{0, 0, (LONG)g_logW, (LONG)g_logH};
    return b;
}
static decltype(&GetCursorPos) o_GetCursorPos;
static BOOL WINAPI h_GetCursorPos(LPPOINT p) {
    BOOL b = o_GetCursorPos(p);
    if (b && p && Borderless()) {
        LONG x = p->x - g_monRect.left, y = p->y - g_monRect.top;
        PhysToLogical(x, y);
        p->x = x; p->y = y;
    }
    return b;
}
static decltype(&ScreenToClient) o_ScreenToClient;
static BOOL WINAPI h_ScreenToClient(HWND hw, LPPOINT p) {
    if (hw == g_gameWnd && Borderless()) return TRUE;   // virtual desktop: client = screen
    return o_ScreenToClient(hw, p);
}
static decltype(&ClientToScreen) o_ClientToScreen;
static BOOL WINAPI h_ClientToScreen(HWND hw, LPPOINT p) {
    if (hw == g_gameWnd && Borderless()) return TRUE;
    return o_ClientToScreen(hw, p);
}
static void FixMouseMsg(MSG* m) {
    if (m && m->hwnd == g_gameWnd && g_gameWnd) OnGameKeyMessage(m);
    if (!m || m->hwnd != g_gameWnd || !Borderless()) return;
    if (m->message >= WM_MOUSEFIRST && m->message <= WM_MOUSELAST && m->message != WM_MOUSEWHEEL && m->message != WM_MOUSEHWHEEL) {
        LONG x = (short)LOWORD(m->lParam), y = (short)HIWORD(m->lParam);
        PhysToLogical(x, y);
        m->lParam = MAKELPARAM((short)x, (short)y);
    }
    if (m->message == WM_MOUSEWHEEL || m->message == WM_MOUSEHWHEEL) {   // screen coordinates
        LONG x = (short)LOWORD(m->lParam) - g_monRect.left, y = (short)HIWORD(m->lParam) - g_monRect.top;
        PhysToLogical(x, y);
        m->lParam = MAKELPARAM((short)x, (short)y);
    }
}
static decltype(&GetSystemMetrics) o_GetSystemMetrics;
static int WINAPI h_GetSystemMetrics(int i) {
    if (Borderless()) {
        if (i == SM_CXSCREEN || i == SM_CXFULLSCREEN || i == SM_CXMAXIMIZED || i == SM_CXVIRTUALSCREEN) return g_logW;
        if (i == SM_CYSCREEN || i == SM_CYFULLSCREEN || i == SM_CYMAXIMIZED || i == SM_CYVIRTUALSCREEN) return g_logH;
    }
    return o_GetSystemMetrics(i);
}
static decltype(&GetMonitorInfoA) o_GetMonitorInfoA;
static BOOL WINAPI h_GetMonitorInfoA(HMONITOR m, LPMONITORINFO mi) {
    BOOL b = o_GetMonitorInfoA(m, mi);
    if (b && mi && Borderless()) { mi->rcMonitor = RECT{0, 0, (LONG)g_logW, (LONG)g_logH}; mi->rcWork = mi->rcMonitor; }
    return b;
}
static decltype(&PeekMessageA) o_PeekMessageA;
static BOOL WINAPI h_PeekMessageA(LPMSG m, HWND hw, UINT a, UINT b, UINT rem) {
    BOOL r = o_PeekMessageA(m, hw, a, b, rem);
    if (r && (rem & PM_REMOVE)) FixMouseMsg(m);
    return r;
}
static decltype(&GetMessageA) o_GetMessageA;
static BOOL WINAPI h_GetMessageA(LPMSG m, HWND hw, UINT a, UINT b) {
    BOOL r = o_GetMessageA(m, hw, a, b);
    if (r > 0) FixMouseMsg(m);
    return r;
}

// =============================================================================================
static void InstallHooks() {
    HMODULE exe = GetModuleHandleA(nullptr);
#define IAT(dll, fn) o_##fn = (decltype(o_##fn))PatchIat(exe, dll, #fn, (void*)h_##fn); if (!o_##fn) Log("import %s not found", #fn);
    IAT("USER32.dll", CreateWindowExW)
    IAT("USER32.dll", SetWindowPos)
    IAT("USER32.dll", MoveWindow)
    IAT("USER32.dll", SetWindowLongPtrA)
    IAT("USER32.dll", SetWindowLongA)
    IAT("USER32.dll", GetClientRect)
    IAT("USER32.dll", GetWindowRect)
    IAT("USER32.dll", GetCursorPos)
    IAT("USER32.dll", ScreenToClient)
    IAT("USER32.dll", ClientToScreen)
    IAT("USER32.dll", PeekMessageA)
    IAT("USER32.dll", GetMessageA)
    IAT("USER32.dll", GetSystemMetrics)
    IAT("USER32.dll", GetMonitorInfoA)
#undef IAT
    PatchIat(exe, "KERNEL32.dll", "QueryPerformanceCounter", (void*)h_QueryPerformanceCounter);
    PatchIat(exe, "KERNEL32.dll", "GetTickCount", (void*)h_GetTickCount);
    PatchIat(exe, "WINMM.dll", "timeGetTime", (void*)h_timeGetTime);
    {
        // movie player: call qword ptr [GetClientRect IAT] at 0x14015ab71
        BYTE* c = (BYTE*)0x14015ab71;
        if (!IsBadReadPtr(c, 6) && c[0] == 0xFF && c[1] == 0x15 && c + 6 + *(int*)(c + 2) == (BYTE*)0x14029c688) g_videoRectRet = c + 6;
        else Log("movie player call site not found (different game version?) - movies stay at the stage size");
    }
    if (g_cfg.nativeText) {
        // verify the engine build before touching its code
        BYTE* gc = (BYTE*)0x140164700;
        static const BYTE kGlyphCache[] = {0x48, 0x8B, 0xC4, 0x55, 0x56};   // mov rax,rsp; push rbp; push rsi
        void** rvt = (void**)kRastVtbl;
        BYTE* call = (BYTE*)0x140168939;   // call FT_Request_Size inside the rasterizer
        bool ok = !IsBadReadPtr(gc, 8) && !IsBadReadPtr(rvt, 0x28) && rvt[4] == (void*)0x1401688a0 && call[0] == 0xE8 &&
                  call + 5 + *(int*)(call + 1) == (BYTE*)0x1401ea4b0;
        if (ok) {
            p_Rast = (PFN_Rast)0x1401688a0;
            p_ReqSize = (PFN_ReqSize)0x1401ea4b0;
            o_GlyphCache = (PFN_GlyphCache)InlineHook64(gc, sizeof kGlyphCache, kGlyphCache, (void*)h_GlyphCache);
        }
        if (!o_GlyphCache) { Log("glyph functions not found (different game version?) - native text off"); g_cfg.nativeText = 0; }
        else Log("native text: glyph cache hooked");
    }
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        InitDir(inst);
        LoadConfig();
        LogOpen("ShellUpscale.log");
        char exe[MAX_PATH];
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        Log("ShellUpscale loaded into %s", exe);
        Log("config: Borderless=%d RenderScale=%d NativeText=%d ArtFilter=%d Sharpen=%d Monitor=%d", g_cfg.borderless, g_cfg.renderScale, g_cfg.nativeText,
            g_cfg.artFilter, g_cfg.sharpen, g_cfg.monitor);
        ResolveForwards();
        InitializeCriticalSection(&g_timeCs);
        { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpcFreq = f.QuadPart; }
        InstallHooks();
        CloseHandle(CreateThread(nullptr, 0, ShaderThread, nullptr, 0, nullptr));
    }
    return TRUE;
}
