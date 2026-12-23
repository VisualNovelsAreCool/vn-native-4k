// MuramasaUpscale: d3d11.dll proxy for Full Metal Daemon Muramasa (GOG/English, Nitroplus "Diesel" engine).
//  - Borderless fullscreen window at the monitor's resolution (DPI aware), mouse mapped back for the engine.
//  - Native-resolution rendering: the engine's 1024x576 render targets are created at screen size.
//  - Art upscaling: each 2D texture gets a one-time hi-res copy (FSR 1.0 / Lanczos / bicubic ...).
//  - Native-resolution text: every glyph is re-rendered by GDI at the screen scale into a hi-res
//    copy of the engine's glyph page.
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
    int borderless = 1;    // borderless window covering the monitor
    int renderScale = 1;   // render the engine's 1024x576 targets at screen size
    int nativeText = 1;    // re-render glyphs at screen scale
    int artFilter = 6;     // 0 game default, 1 nearest, 2 bilinear, 3 bicubic, 4 lanczos2, 5 lanczos3, 6 FSR
    int sharpen = 25;      // RCAS strength in % (0 = off)
    int monitor = 0;       // 0 = primary, N = Nth monitor
    int hotkeys = 1;
    int verbose = 0;
    int blockExclusive = 1;  // keep borderless even if the launcher asked for exclusive fullscreen
    int skipIntro = 1;       // fast-forward the startup sequence when it's one already seen
    int osd = 1;             // on-screen messages when settings change
} g_cfg;
static const char* kSec = "Muramasa";
static int IniInt(const char* k, int d) { return GetPrivateProfileIntA(kSec, k, d, g_iniPath); }
static void IniPut(const char* k, int v) {
    char b[32]; snprintf(b, sizeof b, "%d", v);
    WritePrivateProfileStringA(kSec, k, b, g_iniPath);
}
static void LoadConfig() {
    snprintf(g_iniPath, sizeof g_iniPath, "%sMuramasaUpscale.ini", g_dir);
    if (GetFileAttributesA(g_iniPath) == INVALID_FILE_ATTRIBUTES) {
        FILE* f = fopen(g_iniPath, "w");
        if (f) {
            fputs("; MuramasaUpscale settings. Hotkeys in game: F9 / Shift+F9 = art filter, F10 / Shift+F10 = sharpening,\n"
                  "; F8 = compare with the unmodded look (art + text), F6 = on-screen messages on/off.\n"
                  "[Muramasa]\n"
                  "; 1 = borderless window covering the whole monitor (pick Windowed in the launcher)\n"
                  "Borderless=1\n"
                  "; Monitor for the borderless window: 0 = primary, 1/2/3... = that monitor\n"
                  "Monitor=0\n"
                  "; 1 = render the game at your screen resolution instead of 1024x576\n"
                  "RenderScale=1\n"
                  "; 1 = draw all text natively at your screen resolution\n"
                  "NativeText=1\n"
                  "; Upscaler for 2D art: 0 game default, 1 nearest, 2 bilinear, 3 bicubic, 4 Lanczos-2, 5 Lanczos-3, 6 FSR 1.0\n"
                  "ArtFilter=6\n"
                  "; Sharpening (RCAS) on upscaled art, 0-100 (0 = off)\n"
                  "Sharpen=25\n"
                  "; 1 = ignore requests for exclusive fullscreen and stay borderless\n"
                  "BlockExclusiveFullscreen=1\n"
                  "; 1 = fast-forward the warnings, logos and opening before the title menu. A new opening (e.g. after\n"
                  ";     finishing a route) is detected and plays normally once. Hold Shift while the game starts to watch it.\n"
                  "SkipIntro=1\n"
                  "; 1 = show a small on-screen message when a setting changes (F6 toggles)\n"
                  "OSD=1\n"
                  "Hotkeys=1\n"
                  "; 1 = detailed log in MuramasaUpscale.log\n"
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
    g_cfg.skipIntro = IniInt("SkipIntro", 1);
    g_cfg.osd = IniInt("OSD", 1);
    // settings added in later versions: append them to an existing ini so they're discoverable
    char tmp[16];
    if (!GetPrivateProfileStringA(kSec, "SkipIntro", "", tmp, sizeof tmp, g_iniPath)) IniPut("SkipIntro", 1);
    if (!GetPrivateProfileStringA(kSec, "OSD", "", tmp, sizeof tmp, g_iniPath)) IniPut("OSD", 1);
    if (g_cfg.artFilter < 0 || g_cfg.artFilter > 6) g_cfg.artFilter = 6;
    if (g_cfg.sharpen < 0) g_cfg.sharpen = 0;
    if (g_cfg.sharpen > 100) g_cfg.sharpen = 100;
}
#define VLOG(...) do { if (g_cfg.verbose) Log(__VA_ARGS__); } while (0)

// =============================================================================================
// Screen geometry
// =============================================================================================
static const UINT kInternalW = 1024, kInternalH = 576;   // the engine's composition size
static HWND g_gameWnd = nullptr;
static RECT g_monRect = {};          // borderless target rect (physical pixels)
static UINT g_logW = 0, g_logH = 0;  // back buffer size the game asked for
static UINT g_physW = 0, g_physH = 0;  // back buffer size we actually use
static float g_bbScale = 1, g_bbOffX = 0, g_bbOffY = 0;  // logical back buffer -> physical
static float g_S = 1;                // internal render-target scale (1 = off)
static bool g_compare = false;       // F8: show the unmodded art/text
static std::atomic<int> g_artGen{1}; // bumped when the art filter changes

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
struct PendingGlyph {
    int x, y;            // top-left in the hi-res page
    int w, h;            // hi-res bitmap size
    std::vector<BYTE> a; // coverage 0..255
    int x1, y1, w1, h1;  // where the 1x bitmap should be (for verification and colour)
    std::vector<BYTE> a1;
};
struct TexInfo {
    UINT64 id = 0;
    UINT w = 0, h = 0, fmt = 0, bind = 0, usage = 0, mips = 1, arr = 1;
    bool scaledRT = false;     // created larger than the game asked
    float fx = 1, fy = 1, ox = 0, oy = 0;   // logical -> physical pixel transform
    bool isBackbuffer = false;
    ID3D11ShaderResourceView* ownSrv = nullptr;   // for resampling copies
    ID3D11RenderTargetView* ownRtv = nullptr;
    UINT version = 1;          // bumped on every content change
    // art shadow
    Shadow art;
    UINT artVersion = 0;
    int artGen = 0;
    bool artFailed = false;
    UINT snapshotVersion = 0;   // art holds a full-res snapshot taken at this version
    // glyph page shadow
    bool isPage = false;
    Shadow page;
    std::vector<PendingGlyph> pending;
    int glyphsDone = 0;
};
static std::recursive_mutex g_texMx;
static std::unordered_map<void*, std::unique_ptr<TexInfo>> g_tex;
static std::atomic<UINT64> g_nextId{1};
struct DeadTex { void* key; UINT64 id; };
static std::vector<DeadTex> g_dead;   // guarded by g_texMx

// {6c1f7a52-5e0d-4d8b-9a31-0b9e2f4c7d11}
static const GUID kTrackerGuid = {0x6c1f7a52, 0x5e0d, 0x4d8b, {0x9a, 0x31, 0x0b, 0x9e, 0x2f, 0x4c, 0x7d, 0x11}};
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
        {
            std::lock_guard<std::recursive_mutex> lk(g_texMx);
            g_dead.push_back({k->key, k->id});
        }
        delete k;
    }
    return r;
}
static IUnknownVtbl g_trackerVtbl = {Tr_QI, Tr_AddRef, Tr_Release};

static TexInfo* FindTex(void* res) {   // caller holds g_texMx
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
static ID3D11DeviceContext4* g_real = nullptr;    // real immediate context
static CtxWrap* g_wrap = nullptr;                 // what the game sees
static ID3D11DeviceContext4Vtbl g_wrapVtbl;
static ID3D11DeviceContext* g_def = nullptr;      // deferred context for the mod's own passes
static IDXGISwapChain* g_swap = nullptr;

static HRESULT(STDMETHODCALLTYPE* o_CreateTexture2D)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*,
                                                     const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);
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
typedef HRESULT(WINAPI* PFN_D3DCompile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR,
                                        LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
static PFN_D3DCompile p_D3DCompile = nullptr;
enum { SH_VS, SH_COPY, SH_ART0, SH_OSD = SH_ART0 + 12 };   // SH_ART0 + (art-1)*2 + sharpen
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

// Hitch profiler: time spent in the mod's own work per frame, logged whenever a frame takes long.
enum { PF_ART, PF_ARTALLOC, PF_PAGE, PF_GLYPH, PF_FONT, PF_CREATE, PF_PRESENT, PF_OSD, PF_MAP, PF_COPY, PF_UPLOAD, PF_FILE, PF_N };
static const char* kPfNames[PF_N] = {"art", "art-alloc", "page", "glyph", "font", "create-tex", "present", "osd", "map (game)", "copy (game)", "upload (game)", "file read (game)"};
static double g_pfMs[PF_N];
static int g_pfCount[PF_N];
static double PfNow() {
    static double inv = 0;
    LARGE_INTEGER c;
    if (!inv) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); inv = 1000.0 / f.QuadPart; }
    QueryPerformanceCounter(&c);
    return c.QuadPart * inv;
}
struct PfScope {
    int k; double t0;
    explicit PfScope(int kind) : k(kind), t0(PfNow()) {}
    ~PfScope() { g_pfMs[k] += PfNow() - t0; g_pfCount[k]++; }
};
static void OnBootTexture(const D3D11_TEXTURE2D_DESC* d, const D3D11_SUBRESOURCE_DATA* init);
static void BeginBoot();
static void StartIntroSkip();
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
    snprintf(path, sizeof path, "%sMuramasaUpscale_shaders.cache", g_dir);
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
static bool EnsureGpuObjects() {   // render thread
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

// One full-viewport pass on the deferred context; executed on the immediate context with its state
// restored afterwards, so the game's pipeline state is never disturbed.
static void RunPass(ID3D11ShaderResourceView* src, float srcW, float srcH, const float uv[4],
                    ID3D11RenderTargetView* dst, const D3D11_VIEWPORT& vp, int ps, float fade = -1) {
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
static int g_artBudget = 0;    // passes left this frame
static int g_statArt = 0, g_statArtFrame = 0;

static bool ArtEligible(TexInfo* t) {
    if (t->isPage || t->scaledRT || t->artFailed) return false;
    if (t->bind & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL)) return false;
    if (!(t->bind & D3D11_BIND_SHADER_RESOURCE)) return false;
    if (t->mips != 1 || t->arr != 1) return false;
    if (t->fmt != DXGI_FORMAT_R8G8B8A8_UNORM && t->fmt != DXGI_FORMAT_B8G8R8A8_UNORM &&
        t->fmt != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB && t->fmt != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
        t->fmt != DXGI_FORMAT_B8G8R8X8_UNORM)
        return false;
    if (t->w < 8 || t->h < 8) return false;   // lookup tables, gradients
    return true;
}
// Returns the SRV to bind instead of `srv` (or srv itself).
static ID3D11ShaderResourceView* ArtShadowFor(TexInfo* t, ID3D11ShaderResourceView* srv) {
    if (g_cfg.artFilter == 0 || !ArtEligible(t)) return srv;
    int gen = g_artGen;
    if (t->art.srv && t->snapshotVersion == t->version) return t->art.srv;
    bool fresh = t->art.srv && t->artVersion == t->version && t->artGen == gen;
    if (fresh) return t->art.srv;
    if (!EnsureGpuObjects()) return t->art.srv && t->artVersion == t->version ? t->art.srv : srv;
    if (g_artBudget <= 0) {
        // over budget this frame: keep using an older copy if the pixels haven't changed
        return t->art.srv && t->artVersion == t->version ? t->art.srv : srv;
    }
    float sc = g_S;
    UINT maxDim = t->w > t->h ? t->w : t->h;
    if (maxDim * sc > 8192) sc = 8192.0f / maxDim;
    if ((double)t->w * t->h * sc * sc > 24e6) sc = (float)sqrt(24e6 / ((double)t->w * t->h));
    if (sc < 1.2f) { t->artFailed = true; return srv; }
    UINT pw = (UINT)lroundf(t->w * sc), ph = (UINT)lroundf(t->h * sc);
    if (!t->art.tex || t->art.w != pw || t->art.h != ph) {
        PfScope pf(PF_ARTALLOC);
        DXGI_FORMAT f = (DXGI_FORMAT)t->fmt;
        if (!MakeShadow(t->art, pw, ph, f, true)) { t->artFailed = true; Log("art shadow alloc failed %ux%u", pw, ph); return srv; }
    }
    int ps = SH_ART0 + (g_cfg.artFilter - 1) * 2 + (g_cfg.sharpen > 0 ? 1 : 0);
    float uv[4] = {0, 0, 1, 1};
    D3D11_VIEWPORT vp = {0, 0, (float)pw, (float)ph, 0, 1};
    { PfScope pf(PF_ART); RunPass(srv, (float)t->w, (float)t->h, uv, t->art.rtv, vp, ps); }
    t->artVersion = t->version;
    t->artGen = gen;
    g_artBudget--;
    g_statArt++;
    return t->art.srv;
}

// =============================================================================================
// Glyph pages (native text)
// =============================================================================================
struct HiGlyph {
    UINT seq = 0;
    bool valid = false;
    int ox1, oy1, w1, h1, asc1;     // 1x metrics
    std::vector<BYTE> a1;           // 1x coverage
    int oxH, oyH, wH, hH;           // hi-res metrics
    std::vector<BYTE> aH;           // hi-res coverage
};
static thread_local HiGlyph t_glyph;
static thread_local UINT t_glyphSeq = 0;
static std::mutex g_fontMx;
static std::unordered_map<std::string, HFONT> g_hiFonts;   // keyed by the game font's LOGFONT (handles get reused)
static float g_textS = 0;   // scale the glyphs are rendered at (fixed once rendering starts)

static void GrayToAlpha(const BYTE* src, int w, int h, std::vector<BYTE>& out) {
    int pitch = (w + 3) & ~3;
    out.resize((size_t)w * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int v = src[y * pitch + x];
            out[(size_t)y * w + x] = (BYTE)(v >= 64 ? 255 : v * 255 / 64);
        }
}

static decltype(&GetGlyphOutlineW) o_GetGlyphOutlineW;
static DWORD WINAPI h_GetGlyphOutlineW(HDC dc, UINT ch, UINT fmt, LPGLYPHMETRICS gm, DWORD cb, LPVOID buf, const MAT2* m) {
    DWORD r = o_GetGlyphOutlineW(dc, ch, fmt, gm, cb, buf, m);
    if (!g_cfg.nativeText || g_textS <= 1.01f || !cb || !buf || r == GDI_ERROR || !gm) return r;
    if (fmt != GGO_GRAY8_BITMAP && fmt != GGO_BITMAP) return r;
    HFONT f1 = (HFONT)GetCurrentObject(dc, OBJ_FONT);
    HFONT fh = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_fontMx);
        LOGFONTW lf;
        if (!GetObjectW(f1, sizeof lf, &lf)) return r;
        std::string key((const char*)&lf, sizeof lf);
        auto it = g_hiFonts.find(key);
        if (it != g_hiFonts.end()) fh = it->second;
        else {
            PfScope pf(PF_FONT);
            lf.lfHeight = (LONG)lroundf(lf.lfHeight * g_textS);
            lf.lfWidth = (LONG)lroundf(lf.lfWidth * g_textS);
            fh = CreateFontIndirectW(&lf);
            char face[64] = {};
            WideCharToMultiByte(CP_UTF8, 0, lf.lfFaceName, -1, face, 63, 0, 0);
            Log("hi-res font '%s' height %ld (x%.3f) italic=%d weight=%ld", face, lf.lfHeight, g_textS, lf.lfItalic, lf.lfWeight);
            g_hiFonts[key] = fh;
        }
    }
    if (!fh) return r;
    PfScope pf(PF_GLYPH);
    static thread_local HDC memDc = nullptr;
    if (!memDc) memDc = CreateCompatibleDC(nullptr);
    HGDIOBJ old = SelectObject(memDc, fh);
    TEXTMETRICW tm1;
    GetTextMetricsW(dc, &tm1);
    GLYPHMETRICS gh;
    MAT2 ident = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};
    const MAT2* mm = m ? m : &ident;
    DWORD need = o_GetGlyphOutlineW(memDc, ch, GGO_GRAY8_BITMAP, &gh, 0, nullptr, mm);
    HiGlyph& g = t_glyph;
    g.valid = false;
    if (need != GDI_ERROR && need > 0) {
        std::vector<BYTE> tmp(need);
        if (o_GetGlyphOutlineW(memDc, ch, GGO_GRAY8_BITMAP, &gh, need, tmp.data(), mm) != GDI_ERROR) {
            g.wH = gh.gmBlackBoxX; g.hH = gh.gmBlackBoxY;
            g.oxH = gh.gmptGlyphOrigin.x; g.oyH = gh.gmptGlyphOrigin.y;
            GrayToAlpha(tmp.data(), g.wH, g.hH, g.aH);
            g.w1 = gm->gmBlackBoxX; g.h1 = gm->gmBlackBoxY;
            g.ox1 = gm->gmptGlyphOrigin.x; g.oy1 = gm->gmptGlyphOrigin.y;
            g.asc1 = tm1.tmAscent;
            if (fmt == GGO_GRAY8_BITMAP) GrayToAlpha((const BYTE*)buf, g.w1, g.h1, g.a1);
            else g.a1.clear();
            g.valid = true;
        }
    }
    SelectObject(memDc, old);
    g.seq = ++t_glyphSeq;
    return r;
}

// exe 0x4A3AF0 (thiscall, ret 8): glyph cache lookup/insert. Returns a record:
//   +0 page object (Mware texture interface), +4 x, +8 y of the glyph cell in the page.
typedef void*(__attribute__((thiscall)) * PFN_GlyphCache)(void*, unsigned, int);
static PFN_GlyphCache o_GlyphCache = nullptr;
static int g_statGlyph = 0;
static void* __attribute__((fastcall)) h_GlyphCache(void* self, void* /*edx*/, unsigned ch, int italic) {
    UINT before = t_glyphSeq;
    void* rec = o_GlyphCache(self, ch, italic);
    if (!rec || t_glyphSeq == before || !t_glyph.valid || g_textS <= 1.01f) return rec;
    BYTE* page = *(BYTE**)rec;
    if (!page) return rec;
    int x = ((int*)rec)[1], y = ((int*)rec)[2];
    void* tex = *(void**)(page + 0x7c);
    const HiGlyph& g = t_glyph;
    float S = g_textS;
    // The engine puts the 1x bitmap at (x + max(originX,0), y + ascent - originY), i.e. the pen is at
    // (x + max(ox,0) - ox, y + ascent). Place the hi-res bitmap around the same pen position, scaled.
    int penX1 = x + (g.ox1 > 0 ? g.ox1 : 0) - g.ox1;
    int base1 = y + g.asc1;
    PendingGlyph p;
    p.x = (int)lroundf(penX1 * S) + g.oxH;
    p.y = (int)lroundf(base1 * S) - g.oyH;
    p.w = g.wH; p.h = g.hH;
    p.a = g.aH;
    p.x1 = penX1 + g.ox1; p.y1 = base1 - g.oy1; p.w1 = g.w1; p.h1 = g.h1;
    p.a1 = g.a1;
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    TexInfo* t = FindTex(tex);
    if (!t) {
        static int warned = 0;
        if (warned++ < 5) Log("glyph page texture %p not tracked (page obj %p)", tex, page);
        return rec;
    }
    if (!t->isPage) {
        t->isPage = true;
        t->art.Release();
        VLOG("glyph page %p %ux%u", tex, t->w, t->h);
    }
    t->pending.push_back(std::move(p));
    g_statGlyph++;
    return rec;
}

static int g_verifyLeft = 40;
// Page contents were just uploaded by the engine (data = the full 1x page). Draw the queued hi-res
// glyphs into the page's shadow.
static void UpdatePageShadow(TexInfo* t, const void* data, UINT pitch) {
    if (t->pending.empty()) return;
    PfScope pf(PF_PAGE);
    UINT pw = (UINT)lroundf(t->w * g_textS), ph = (UINT)lroundf(t->h * g_textS);
    if (!t->page.tex) {
        if (!MakeShadow(t->page, pw, ph, (DXGI_FORMAT)t->fmt, false)) { Log("page shadow alloc failed"); t->pending.clear(); return; }
        std::vector<DWORD> zero((size_t)pw * ph, 0x00FFFFFF);
        g_real->lpVtbl->UpdateSubresource(g_real, (ID3D11Resource*)t->page.tex, 0, nullptr, zero.data(), pw * 4, 0);
    }
    for (auto& p : t->pending) {
        // colour: take the 1x page colour under the glyph's most opaque pixel (normally white)
        DWORD rgb = 0x00FFFFFF;
        if (data && p.w1 > 0 && p.h1 > 0) {
            int best = -1;
            for (int yy = 0; yy < p.h1; yy++)
                for (int xx = 0; xx < p.w1; xx++) {
                    int X = p.x1 + xx, Y = p.y1 + yy;
                    if (X < 0 || Y < 0 || X >= (int)t->w || Y >= (int)t->h) continue;
                    DWORD px = ((const DWORD*)((const BYTE*)data + (size_t)Y * pitch))[X];
                    int a = px >> 24;
                    if (a > best) { best = a; rgb = px & 0x00FFFFFF; }
                }
            if (g_verifyLeft > 0 && !p.a1.empty()) {   // diagnostics: does the 1x placement formula match?
                g_verifyLeft--;
                int diff = 0, n = 0;
                for (int yy = 0; yy < p.h1; yy++)
                    for (int xx = 0; xx < p.w1; xx++) {
                        int X = p.x1 + xx, Y = p.y1 + yy;
                        if (X < 0 || Y < 0 || X >= (int)t->w || Y >= (int)t->h) continue;
                        int a = ((const DWORD*)((const BYTE*)data + (size_t)Y * pitch))[X] >> 24;
                        diff += abs(a - p.a1[(size_t)yy * p.w1 + xx]);
                        n++;
                    }
                VLOG("glyph verify at %d,%d %dx%d: mean |diff| %.1f over %d px", p.x1, p.y1, p.w1, p.h1, n ? (double)diff / n : -1.0, n);
            }
        }
        int x0 = p.x < 0 ? 0 : p.x, y0 = p.y < 0 ? 0 : p.y;
        int x1 = p.x + p.w > (int)pw ? (int)pw : p.x + p.w, y1 = p.y + p.h > (int)ph ? (int)ph : p.y + p.h;
        if (x1 <= x0 || y1 <= y0) continue;
        std::vector<DWORD> px((size_t)(x1 - x0) * (y1 - y0));
        for (int yy = y0; yy < y1; yy++)
            for (int xx = x0; xx < x1; xx++)
                px[(size_t)(yy - y0) * (x1 - x0) + (xx - x0)] = ((DWORD)p.a[(size_t)(yy - p.y) * p.w + (xx - p.x)] << 24) | rgb;
        D3D11_BOX box = {(UINT)x0, (UINT)y0, 0, (UINT)x1, (UINT)y1, 1};
        g_real->lpVtbl->UpdateSubresource(g_real, (ID3D11Resource*)t->page.tex, 0, &box, px.data(), (x1 - x0) * 4, 0);
        t->glyphsDone++;
    }
    t->pending.clear();
}

// =============================================================================================
// Frame trace (F7, Verbose=1): logs every draw of one frame and dumps the pixel shaders used
// =============================================================================================
static bool g_trace = false;
static std::mutex g_psMx;
static std::unordered_map<void*, std::pair<int, std::vector<BYTE>>> g_psCode;   // shader -> (index, bytecode)
static void* g_curPS = nullptr;
static HRESULT(STDMETHODCALLTYPE* o_CreatePixelShader)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11PixelShader**);
static HRESULT STDMETHODCALLTYPE h_CreatePixelShader(ID3D11Device* d, const void* bc, SIZE_T n, ID3D11ClassLinkage* l, ID3D11PixelShader** out) {
    HRESULT hr = o_CreatePixelShader(d, bc, n, l, out);
    if (SUCCEEDED(hr) && out && *out && g_cfg.verbose) {
        std::lock_guard<std::mutex> lk(g_psMx);
        int idx = (int)g_psCode.size();
        g_psCode[*out] = {idx, std::vector<BYTE>((const BYTE*)bc, (const BYTE*)bc + n)};
    }
    return hr;
}
typedef HRESULT(WINAPI* PFN_D3DDisassemble)(LPCVOID, SIZE_T, UINT, LPCSTR, ID3DBlob**);
static void DumpShader(int idx, const std::vector<BYTE>& code) {
    static PFN_D3DDisassemble dis = nullptr;
    if (!dis) { HMODULE m = LoadLibraryA("d3dcompiler_47.dll"); dis = m ? (PFN_D3DDisassemble)GetProcAddress(m, "D3DDisassemble") : nullptr; }
    if (!dis) return;
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%strace_ps", g_dir);
    CreateDirectoryA(p, nullptr);
    snprintf(p, sizeof p, "%strace_ps/ps_%03d.txt", g_dir, idx);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) return;
    ID3DBlob* b = nullptr;
    if (SUCCEEDED(dis(code.data(), code.size(), 0, nullptr, &b)) && b) {
        if (FILE* f = fopen(p, "wb")) { fwrite(b->lpVtbl->GetBufferPointer(b), 1, b->lpVtbl->GetBufferSize(b), f); fclose(f); }
        b->lpVtbl->Release(b);
    }
}
static std::string DescView(void* view) {
    if (!view) return "-";
    void* res = ((ID3D11View*)view) ? nullptr : nullptr;
    ID3D11Resource* r = nullptr;
    ((ID3D11View*)view)->lpVtbl->GetResource((ID3D11View*)view, &r);
    if (r) r->lpVtbl->Release(r);
    res = r;
    char b[160];
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    TexInfo* t = nullptr;
    for (auto& kv : g_tex) if (kv.first == res) t = kv.second.get();
    if (!t) {   // maybe one of our shadows
        for (auto& kv : g_tex) {
            if (kv.second->art.tex == res) { snprintf(b, sizeof b, "ART(%ux%u)", kv.second->w, kv.second->h); return b; }
            if (kv.second->page.tex == res) { snprintf(b, sizeof b, "PAGE(%ux%u)", kv.second->w, kv.second->h); return b; }
        }
        snprintf(b, sizeof b, "?%p", res);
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
    ID3D11ShaderResourceView* srv[4] = {};
    g_real->lpVtbl->PSGetShaderResources(g_real, 0, 4, srv);
    D3D11_VIEWPORT vp = {}; UINT nvp = 1;
    g_real->lpVtbl->RSGetViewports(g_real, &nvp, &vp);
    int psi = -1;
    {
        std::lock_guard<std::mutex> lk(g_psMx);
        auto it = g_psCode.find(g_curPS);
        if (it != g_psCode.end()) { psi = it->second.first; DumpShader(psi, it->second.second); }
    }
    Log("  %s %u rt=%s vp=%.0f,%.0f %.0fx%.0f ps=%d t0=%s t1=%s t2=%s", what, n, DescView(rt).c_str(), vp.TopLeftX, vp.TopLeftY, vp.Width,
        vp.Height, psi, DescView(srv[0]).c_str(), DescView(srv[1]).c_str(), DescView(srv[2]).c_str());
    if (rt) rt->lpVtbl->Release(rt);
    if (ds) ds->lpVtbl->Release(ds);
    for (auto v : srv) if (v) v->lpVtbl->Release(v);
}
static void STDMETHODCALLTYPE W_PSSetShader(ID3D11DeviceContext4* This, ID3D11PixelShader* ps, ID3D11ClassInstance* const* ci, UINT n) {
    g_curPS = ps;
    g_real->lpVtbl->PSSetShader(g_real, ps, ci, n);
}
static void STDMETHODCALLTYPE W_Draw(ID3D11DeviceContext4* This, UINT n, UINT s) { TraceDraw("Draw", n); g_real->lpVtbl->Draw(g_real, n, s); }
static void STDMETHODCALLTYPE W_DrawIndexed(ID3D11DeviceContext4* This, UINT n, UINT s, INT b) { TraceDraw("DrawIndexed", n); g_real->lpVtbl->DrawIndexed(g_real, n, s, b); }
static void STDMETHODCALLTYPE W_DrawIndexedInstanced(ID3D11DeviceContext4* This, UINT n, UINT i, UINT s, INT b, UINT si) { TraceDraw("DrawIndexedInstanced", n); g_real->lpVtbl->DrawIndexedInstanced(g_real, n, i, s, b, si); }
static void STDMETHODCALLTYPE W_DrawInstanced(ID3D11DeviceContext4* This, UINT n, UINT i, UINT s, UINT si) { TraceDraw("DrawInstanced", n); g_real->lpVtbl->DrawInstanced(g_real, n, i, s, si); }

// =============================================================================================
// Context wrapper overrides
// =============================================================================================
static float g_curFx = 1, g_curFy = 1, g_curOx = 0, g_curOy = 0;   // transform of bound RT0
static bool g_curScaled = false;
static bool g_curIsBackbuffer = false;
static D3D11_VIEWPORT g_logVp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
static UINT g_logVpN = 0;
static D3D11_RECT g_logSc[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
static UINT g_logScN = 0;
static ID3D11ShaderResourceView* g_logSrv[16] = {};   // what the game bound (no refs held)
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
static void STDMETHODCALLTYPE W_PSSetShaderResources(ID3D11DeviceContext4* This, UINT start, UINT n,
                                                      ID3D11ShaderResourceView* const* v) {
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
    g_curFx = fx; g_curFy = fy; g_curOx = ox; g_curOy = oy; g_curScaled = scaled; g_curIsBackbuffer = bb;
    if (bb && rt0 && !g_bbClearedThisFrame && (ox > 0.5f || oy > 0.5f)) {
        float black[4] = {0, 0, 0, 1};
        g_real->lpVtbl->ClearRenderTargetView(g_real, rt0, black);   // letterbox bars
    }
    if (bb) g_bbClearedThisFrame = true;
    if (changed) { ApplyViewports(); ApplyScissors(); }
    if (scaledChanged) ReapplySrvs();
}
static void STDMETHODCALLTYPE W_OMSetRenderTargets(ID3D11DeviceContext4* This, UINT n, ID3D11RenderTargetView* const* rtv,
                                                    ID3D11DepthStencilView* dsv) {
    g_real->lpVtbl->OMSetRenderTargets(g_real, n, rtv, dsv);
    OnRenderTargetChange(n && rtv ? rtv[0] : nullptr);
}
static void STDMETHODCALLTYPE W_OMSetRenderTargetsAndUAVs(ID3D11DeviceContext4* This, UINT n, ID3D11RenderTargetView* const* rtv,
                                                           ID3D11DepthStencilView* dsv, UINT uavStart, UINT nUav,
                                                           ID3D11UnorderedAccessView* const* uav, const UINT* counts) {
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
// The engine reads viewports/scissors back (save/restore); give it the values it set.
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
    for (UINT i = 0; i < n && v; i++)   // hand back what the game bound, not our hi-res copies
        if (start + i < 16 && v[i] && v[i] != g_logSrv[start + i] && g_logSrv[start + i]) {
            v[i]->lpVtbl->Release(v[i]);
            v[i] = g_logSrv[start + i];
            v[i]->lpVtbl->AddRef(v[i]);
        }
}
static void Touch(void* res) {   // content changed
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    if (TexInfo* t = FindTex(res)) t->version++;
}
static void STDMETHODCALLTYPE W_UpdateSubresource(ID3D11DeviceContext4* This, ID3D11Resource* r, UINT sub, const D3D11_BOX* box,
                                                   const void* data, UINT rp, UINT dp) {
    { PfScope pf(PF_UPLOAD); g_real->lpVtbl->UpdateSubresource(g_real, r, sub, box, data, rp, dp); }
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    TexInfo* t = FindTex(r);
    if (!t) return;
    t->version++;
    if (g_cfg.verbose && t->w >= 640 && !t->isPage) { static int n = 0; if (n++ % 60 == 0) Log("upload #%d to %ux%u tex id %llu (frame %d)", n, t->w, t->h, (unsigned long long)t->id, 0); }
    if (t->isPage && g_cfg.nativeText && !box) UpdatePageShadow(t, data, rp);
    if (t->scaledRT) VLOG("UpdateSubresource into a scaled render target (%ux%u) - not resampled", t->w, t->h);
}
static void STDMETHODCALLTYPE W_UpdateSubresource1(ID3D11DeviceContext4* This, ID3D11Resource* r, UINT sub, const D3D11_BOX* box,
                                                    const void* data, UINT rp, UINT dp, UINT flags) {
    g_real->lpVtbl->UpdateSubresource1(g_real, r, sub, box, data, rp, dp, flags);
    Touch(r);
}
static HRESULT STDMETHODCALLTYPE W_Map(ID3D11DeviceContext4* This, ID3D11Resource* r, UINT sub, D3D11_MAP type, UINT flags,
                                       D3D11_MAPPED_SUBRESOURCE* m) {
    HRESULT hr;
    { PfScope pf(PF_MAP); hr = g_real->lpVtbl->Map(g_real, r, sub, type, flags, m); }
    if (SUCCEEDED(hr) && type != D3D11_MAP_READ) Touch(r);
    return hr;
}
static void STDMETHODCALLTYPE W_Unmap(ID3D11DeviceContext4* This, ID3D11Resource* r, UINT sub) {
    g_real->lpVtbl->Unmap(g_real, r, sub);
    Touch(r);   // version bumps after the write is visible too
}

// --- copies between scaled and unscaled textures
static std::unordered_map<UINT64, Shadow> g_tempRT;   // (w,h,fmt) -> temp target
static Shadow* TempRT(UINT w, UINT h, UINT fmt) {
    UINT64 k = ((UINT64)w << 40) | ((UINT64)h << 16) | fmt;
    Shadow& s = g_tempRT[k];
    if (!s.tex && !MakeShadow(s, w, h, (DXGI_FORMAT)fmt, true)) return nullptr;
    return &s;
}
static bool EnsureOwnViews(TexInfo* t, void* res) {
    if (!t->ownSrv && (t->bind & D3D11_BIND_SHADER_RESOURCE))
        g_dev->lpVtbl->CreateShaderResourceView(g_dev, (ID3D11Resource*)res, nullptr, &t->ownSrv);
    if (!t->ownRtv && (t->bind & D3D11_BIND_RENDER_TARGET))
        g_dev->lpVtbl->CreateRenderTargetView(g_dev, (ID3D11Resource*)res, nullptr, &t->ownRtv);
    return true;
}
// Resample src (logical box) into dst at logical (dx,dy). Returns false if it can't.
static bool ScaledCopy(ID3D11Resource* dst, TexInfo* td, UINT dx, UINT dy, ID3D11Resource* src, TexInfo* ts, const D3D11_BOX* box) {
    if (!EnsureGpuObjects()) return false;
    UINT sw = ts ? ts->w : 0, sh = ts ? ts->h : 0;
    if (!ts || !td) return false;
    UINT bx = box ? box->left : 0, by = box ? box->top : 0;
    UINT bw = box ? box->right - box->left : sw, bh = box ? box->bottom - box->top : sh;
    EnsureOwnViews(ts, src);
    // rounded: 424 * (1018 / 424) can come out as 1017.9999, and a copy with the wrong size silently does nothing
    float spw = roundf(sw * ts->fx + 2 * ts->ox), sph = roundf(sh * ts->fy + 2 * ts->oy);   // physical size of src
    if (!ts->scaledRT) { spw = (float)sw; sph = (float)sh; }
    ID3D11ShaderResourceView* srcSrv = ts->ownSrv;
    if (!srcSrv) {   // source can't be sampled (e.g. a render target without SRV): copy it to one that can
        Shadow* cp = TempRT((UINT)spw, (UINT)sph, ts->fmt);
        if (!cp) { Log("ScaledCopy: no temp for unsampleable source (bind 0x%x)", ts->bind); return false; }
        g_real->lpVtbl->CopyResource(g_real, (ID3D11Resource*)cp->tex, src);
        srcSrv = cp->srv;
    }
    // Snapshot of a hi-res target into a normal texture (e.g. for scene transitions): also keep a
    // full-resolution copy as that texture's hi-res version.
    if (ts->scaledRT && !td->scaledRT && !box && dx == 0 && dy == 0 && td->w == ts->w && td->h == ts->h && ArtEligible(td) &&
        (td->fmt == ts->fmt) && ts->ox == 0 && ts->oy == 0) {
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
        if (!td->ownRtv) { Log("ScaledCopy: destination is not a render target (bind 0x%x)", td->bind); return false; }
        D3D11_VIEWPORT vp = {dx * td->fx + td->ox, dy * td->fy + td->oy, bw * td->fx, bh * td->fy, 0, 1};
        RunPass(srcSrv, spw, sph, uv, td->ownRtv, vp, SH_COPY);
        return true;
    }
    // dst is 1x: resample into a temp target of the logical size, then plain copy
    Shadow* tmp = TempRT(bw, bh, td->fmt);
    if (!tmp) { Log("ScaledCopy: temp target %ux%u fmt %u failed", bw, bh, td->fmt); return false; }
    D3D11_VIEWPORT vp = {0, 0, (float)bw, (float)bh, 0, 1};
    RunPass(srcSrv, spw, sph, uv, tmp->rtv, vp, SH_COPY);
    D3D11_BOX b = {0, 0, 0, bw, bh, 1};
    g_real->lpVtbl->CopySubresourceRegion(g_real, dst, 0, dx, dy, 0, (ID3D11Resource*)tmp->tex, 0, &b);
    return true;
}
static void STDMETHODCALLTYPE W_CopyResource(ID3D11DeviceContext4* This, ID3D11Resource* dst, ID3D11Resource* src) {
    if (g_trace) Log("  CopyResource");
    PfScope pfc(PF_COPY);
    {
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        TexInfo* td = FindTex(dst);
        TexInfo* ts = FindTex(src);
        bool sS = ts && ts->scaledRT, dS = td && td->scaledRT;
        if (td) td->version++;
        if (ts && td && (sS != dS || (sS && (ts->fx != td->fx || ts->fy != td->fy)))) {
            if (ScaledCopy(dst, td, 0, 0, src, ts, nullptr)) return;
            Log("CopyResource between scaled/unscaled textures failed (%ux%u bind 0x%x -> %ux%u bind 0x%x usage %u)", ts->w, ts->h, ts->bind,
                td->w, td->h, td->bind, td->usage);
        }
    }
    g_real->lpVtbl->CopyResource(g_real, dst, src);
}
static void STDMETHODCALLTYPE W_CopySubresourceRegion(ID3D11DeviceContext4* This, ID3D11Resource* dst, UINT ds, UINT x, UINT y, UINT z,
                                                       ID3D11Resource* src, UINT ss, const D3D11_BOX* box) {
    if (g_trace) Log("  CopySubresourceRegion at %u,%u", x, y);
    PfScope pfc(PF_COPY);
    {
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        TexInfo* td = FindTex(dst);
        TexInfo* ts = FindTex(src);
        bool sS = ts && ts->scaledRT, dS = td && td->scaledRT;
        if (td) td->version++;
        if (sS && dS && (ts->fx != td->fx || ts->fy != td->fy) && ds == 0 && ss == 0) {
            if (ScaledCopy(dst, td, x, y, src, ts, box)) return;
        }
        if (sS && dS) {   // both scaled: scale the region
            D3D11_BOX b;
            if (box) {
                b = *box;
                b.left = (UINT)(box->left * ts->fx + ts->ox); b.right = (UINT)(box->right * ts->fx + ts->ox);
                b.top = (UINT)(box->top * ts->fy + ts->oy); b.bottom = (UINT)(box->bottom * ts->fy + ts->oy);
            }
            g_real->lpVtbl->CopySubresourceRegion(g_real, dst, ds, (UINT)(x * td->fx + td->ox), (UINT)(y * td->fy + td->oy), z, src, ss,
                                                  box ? &b : nullptr);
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
        IsEqualGUID(riid, IID_ID3D11DeviceContext1) || IsEqualGUID(riid, IID_ID3D11DeviceContext2) ||
        IsEqualGUID(riid, IID_ID3D11DeviceContext3) || IsEqualGUID(riid, IID_ID3D11DeviceContext4)) {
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
    c4->lpVtbl->Release(c4);   // keep the game's own reference count unchanged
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
    g_wrapVtbl.PSSetShader = W_PSSetShader;
    g_wrapVtbl.RSGetViewports = W_RSGetViewports;
    g_wrapVtbl.RSGetScissorRects = W_RSGetScissorRects;
    g_wrapVtbl.PSGetShaderResources = W_PSGetShaderResources;
    g_wrapVtbl.Draw = W_Draw;
    g_wrapVtbl.DrawIndexed = W_DrawIndexed;
    g_wrapVtbl.DrawIndexedInstanced = W_DrawIndexedInstanced;
    g_wrapVtbl.DrawInstanced = W_DrawInstanced;
    g_wrap = new CtxWrap{&g_wrapVtbl, c4, 1};
}
static ID3D11DeviceContext* WrapCtx(ID3D11DeviceContext* real) {
    if (!g_wrap || !real) return real;
    void* r4 = nullptr;
    if (SUCCEEDED(real->lpVtbl->QueryInterface(real, IID_ID3D11DeviceContext4, &r4))) {
        ((IUnknown*)r4)->lpVtbl->Release((IUnknown*)r4);
        if (r4 == (void*)g_real) return (ID3D11DeviceContext*)g_wrap;   // reference already held by caller
    }
    return real;
}

// =============================================================================================
// Device hooks
// =============================================================================================
// Scaled textures report the size the game asked for.
static void(STDMETHODCALLTYPE* o_TexGetDesc)(ID3D11Texture2D*, D3D11_TEXTURE2D_DESC*);
static std::atomic<int> g_getDescCalls{0};
static void STDMETHODCALLTYPE h_TexGetDesc(ID3D11Texture2D* t, D3D11_TEXTURE2D_DESC* d) {
    o_TexGetDesc(t, d);
    g_getDescCalls++;
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    TexInfo* i = FindTex(t);
    if (i && i->scaledRT) { d->Width = i->w; d->Height = i->h; }
}
static HRESULT STDMETHODCALLTYPE h_CreateTexture2D(ID3D11Device* d, const D3D11_TEXTURE2D_DESC* desc,
                                                   const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture2D** out) {
    if (!desc || !out) return o_CreateTexture2D(d, desc, init, out);
    D3D11_TEXTURE2D_DESC nd = *desc;
    // Every render target is enlarged: the screen-sized ones by the screen scale, smaller ones (message
    // windows, effect buffers) by the same factor, bigger ones (large canvases) so they end up about
    // screen-sized. Tiny targets (lookup tables) stay as they are.
    bool scale = g_cfg.renderScale && g_S > 1.01f && (desc->BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL)) &&
                 desc->SampleDesc.Count == 1 && !init && desc->Width >= 16 && desc->Height >= 16 && desc->ArraySize == 1 &&
                 desc->MipLevels <= 1;
    if (scale) {
        UINT mx = desc->Width > desc->Height ? desc->Width : desc->Height;
        float f = g_S;
        if (mx > kInternalW) f = fmaxf(1.0f, g_S * kInternalW / mx);
        if (mx * f > 16384) f = 16384.0f / mx;
        nd.Width = (UINT)lroundf(desc->Width * f);
        nd.Height = (UINT)lroundf(desc->Height * f);
        if (f < 1.01f) scale = false, nd = *desc;
    }
    PfScope pf(PF_CREATE);
    HRESULT hr = o_CreateTexture2D(d, &nd, init, out);
    if (FAILED(hr) && scale) {   // fall back to the normal size
        Log("scaled render target %ux%u failed (0x%lx), using 1x", nd.Width, nd.Height, hr);
        scale = false;
        hr = o_CreateTexture2D(d, desc, init, out);
    }
    if (FAILED(hr) || !*out) return hr;
    if (!o_TexGetDesc) {
        PatchSlot(*out, VT_OFF(ID3D11Texture2DVtbl, GetDesc), (void*)h_TexGetDesc, &o_TexGetDesc);
        Log("texture GetDesc hooked (vtable %p)", *(void**)*out);
    }
    OnBootTexture(desc, init);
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
    tr->lpVtbl->Release((IUnknown*)tr);   // the texture now holds the only reference
    std::lock_guard<std::recursive_mutex> lk(g_texMx);
    auto& slot = g_tex[*out];
    if (slot) FreeTexInfo(slot.get());   // address reused
    slot = std::move(info);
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
    g_bbOffX = floorf((g_physW - g_logW * g_bbScale) * 0.5f);
    g_bbOffY = floorf((g_physH - g_logH * g_bbScale) * 0.5f);
    float s = fminf((float)g_physW / kInternalW, (float)g_physH / kInternalH);
    g_S = g_cfg.renderScale ? s : 1.0f;
    if (g_textS == 0 && g_S > 1.01f) g_textS = g_S;
    Log("back buffer: game %ux%u, real %ux%u (x%.3f, offset %.0f,%.0f); internal scale x%.3f", g_logW, g_logH, g_physW, g_physH,
        g_bbScale, g_bbOffX, g_bbOffY, g_S);
}
static void RegisterBackbuffer(IDXGISwapChain* sc) {
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->lpVtbl->GetBuffer(sc, 0, IID_ID3D11Texture2D, (void**)&bb)) || !bb) return;
    D3D11_TEXTURE2D_DESC d;
    if (o_TexGetDesc) o_TexGetDesc(bb, &d); else bb->lpVtbl->GetDesc(bb, &d);
    if (!o_TexGetDesc) { PatchSlot(bb, VT_OFF(ID3D11Texture2DVtbl, GetDesc), (void*)h_TexGetDesc, &o_TexGetDesc); Log("texture GetDesc hooked via back buffer"); }
    auto info = std::make_unique<TexInfo>();
    info->id = g_nextId++;
    info->w = g_logW; info->h = g_logH; info->fmt = d.Format; info->bind = d.BindFlags; info->usage = d.Usage;
    info->isBackbuffer = true;
    bool differs = d.Width != g_logW || d.Height != g_logH;
    info->scaledRT = differs;
    info->fx = info->fy = g_bbScale; info->ox = g_bbOffX; info->oy = g_bbOffY;
    {
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        auto& slot = g_tex[bb];
        if (slot) FreeTexInfo(slot.get());
        slot = std::move(info);
    }
    bb->lpVtbl->Release(bb);
}

static DWORD g_statT = 0;

// =============================================================================================
// On-screen messages
// =============================================================================================
static std::mutex g_osdMx;
static std::wstring g_osdText;
static DWORD g_osdUntil = 0;
static bool g_osdDirty = false;
static Shadow g_osdTex;
static ID3D11RenderTargetView* g_bbRtv = nullptr;   // released before ResizeBuffers

static void OsdShow(const wchar_t* text, DWORD ms = 2500, bool force = false) {
    if (!g_cfg.osd && !force) return;
    std::lock_guard<std::mutex> lk(g_osdMx);
    g_osdText = text;
    g_osdUntil = GetTickCount() + ms;
    g_osdDirty = true;
}
// Renders the message with GDI (anti-aliased white text on a translucent dark rounded box).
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
            float cov = src[((size_t)y * w + x) * 4 + 1] / 255.0f;   // green channel = grey coverage
            // rounded-corner mask for the box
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
// Intro skip: the engine clock runs fast until the title menu starts polling input
// =============================================================================================
static CRITICAL_SECTION g_timeCs;
static double g_warp = 1.0;
static LONGLONG g_qpcFreq = 1, g_realBase = 0, g_virtBase = 0, g_lastVirt = 0;
static bool g_warpUsed = false;
static const double kWarp = 25.0;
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
static LONGLONG OffsetMs() {   // how far the game's clock is ahead of the real one
    if (!g_warpUsed) return 0;
    LONGLONG real;
    LONGLONG v = VirtQpc(&real);
    return (v - real) * 1000 / g_qpcFreq;
}
static BOOL WINAPI h_QueryPerformanceCounter(LARGE_INTEGER* p) { p->QuadPart = VirtQpc(); return TRUE; }
static DWORD WINAPI h_GetTickCount() { return GetTickCount() + (DWORD)OffsetMs(); }
static DWORD WINAPI h_timeGetTime() { return timeGetTime() + (DWORD)OffsetMs(); }
static LONG WINAPI h_GetMessageTime() { return GetMessageTime() + (LONG)OffsetMs(); }

static std::mutex g_bootMx;
static std::vector<UINT64> g_knownIntro;       // sorted image hashes of startup sequences seen before
static std::vector<UINT64> g_bootSeen;         // this start
static bool g_bootActive = false;              // between device creation and the title menu
static bool g_skipping = false;
static DWORD g_skipStart = 0;
static bool g_newOpening = false;

static void IntroPath(char* p) { snprintf(p, MAX_PATH, "%sMuramasaUpscale_intro.dat", g_dir); }
static void LoadKnownIntro() {
    char p[MAX_PATH]; IntroPath(p);
    if (FILE* f = fopen(p, "rb")) {
        UINT64 h;
        while (fread(&h, 8, 1, f) == 1) g_knownIntro.push_back(h);
        fclose(f);
        std::sort(g_knownIntro.begin(), g_knownIntro.end());
    }
}
static void SaveKnownIntro() {
    char p[MAX_PATH]; IntroPath(p);
    if (FILE* f = fopen(p, "wb")) { fwrite(g_knownIntro.data(), 8, g_knownIntro.size(), f); fclose(f); }
}
static void StopSkip(const char* why) {
    if (!g_skipping) return;
    g_skipping = false;
    SetWarp(1.0);
    Log("intro fast-forward stopped: %s (%lu ms)", why, GetTickCount() - g_skipStart);
}
static void BeginBoot() {   // game device created (the launcher may still be open)
    LoadKnownIntro();
    g_bootActive = true;
}
static void StartIntroSkip() {   // game window created: the startup sequence begins
    if (!g_cfg.skipIntro || !g_bootActive) return;
    if (GetAsyncKeyState(VK_SHIFT) < 0) { Log("Shift held: watching the intro"); return; }
    if (g_knownIntro.empty()) { Log("intro skip: first start, learning the startup sequence (plays normally once)"); return; }
    g_skipping = true;
    g_skipStart = GetTickCount();
    SetWarp(kWarp);
    Log("intro skip: fast-forwarding a known startup sequence (%u known images)", (unsigned)g_knownIntro.size());
}
// Called for every texture the game creates with image data.
static void OnBootTexture(const D3D11_TEXTURE2D_DESC* d, const D3D11_SUBRESOURCE_DATA* init) {
    if (!g_bootActive || !init || !init->pSysMem || d->Width < 64 || d->Height < 64 || d->Format != DXGI_FORMAT_R8G8B8A8_UNORM) return;
    unsigned long long h = 1469598103934665603ull ^ ((UINT64)d->Width << 32 | d->Height);
    for (UINT y = 0; y < d->Height; y += 7) h = Fnv((const BYTE*)init->pSysMem + (size_t)y * init->SysMemPitch, d->Width * 4, h);
    std::lock_guard<std::mutex> lk(g_bootMx);
    if (!g_bootActive) return;
    g_bootSeen.push_back(h);
    if (g_skipping && !std::binary_search(g_knownIntro.begin(), g_knownIntro.end(), h)) {
        g_newOpening = true;
        StopSkip("new image in the startup sequence (new opening)");
        OsdShow(L"New opening detected \x2014 playing it once", 4000);
    }
}
// The title menu polls input for the first time: the startup sequence is over.
static void OnTitleReached() {
    std::lock_guard<std::mutex> lk(g_bootMx);
    if (!g_bootActive) return;
    g_bootActive = false;
    bool wasSkipping = g_skipping;
    DWORD took = GetTickCount() - g_skipStart;
    StopSkip("title menu reached");
    size_t before = g_knownIntro.size();
    for (UINT64 h : g_bootSeen)
        if (!std::binary_search(g_knownIntro.begin(), g_knownIntro.end(), h)) g_knownIntro.push_back(h);
    std::sort(g_knownIntro.begin(), g_knownIntro.end());
    g_knownIntro.erase(std::unique(g_knownIntro.begin(), g_knownIntro.end()), g_knownIntro.end());
    if (g_knownIntro.size() != before) SaveKnownIntro();
    Log("title reached: %u startup images this time, %u new", (unsigned)g_bootSeen.size(), (unsigned)(g_knownIntro.size() - before));
    if (wasSkipping) {
        wchar_t b[100];
        swprintf(b, 100, L"Intro skipped (%.1f s)  \x00B7  hold Shift at launch to watch it", took / 1000.0);
        OsdShow(b, 3000);
    }
}
typedef int(__cdecl* PFN_SqNative)(void*);
static PFN_SqNative o_IsButtonDown = nullptr;
static int __cdecl h_IsButtonDown(void* v) {
    if (g_bootActive) OnTitleReached();
    return o_IsButtonDown(v);
}

// Hotkeys come from the game window's own key messages (seen in the PeekMessage hook), so every
// press is caught exactly once and only while the game has keyboard focus.
static std::atomic<unsigned> g_keyQueue{0};      // bit (vk - VK_F1) set = pressed
static std::atomic<unsigned> g_keyShift{0};      // same bit: Shift was held
static void OnGameKeyMessage(const MSG* m) {
    if (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN) return;
    if (m->wParam < VK_F6 || m->wParam > VK_F10 || (m->lParam & (1 << 30))) return;   // ignore auto-repeat
    unsigned bit = 1u << (m->wParam - VK_F1);
    if (GetKeyState(VK_SHIFT) < 0) g_keyShift |= bit; else g_keyShift &= ~bit;
    g_keyQueue |= bit;
}
static bool g_keyShiftNow = false;
static bool KeyPressed(int vk) {
    unsigned bit = 1u << (vk - VK_F1);
    if (!(g_keyQueue.fetch_and(~bit) & bit)) return false;
    g_keyShiftNow = (g_keyShift & bit) != 0;
    return true;
}
static void Hotkeys() {
    if (!g_cfg.hotkeys) { g_keyQueue = 0; return; }
    bool& shift = g_keyShiftNow;
    if (KeyPressed(VK_F9)) {
        g_cfg.artFilter = (g_cfg.artFilter + (shift ? 6 : 1)) % 7;
        IniPut("ArtFilter", g_cfg.artFilter);
        g_artGen++;
        Log("art filter: %ls", kFilterNames[g_cfg.artFilter]);
        OsdStatus();
    }
    if (KeyPressed(VK_F10)) {
        g_cfg.sharpen = shift ? (g_cfg.sharpen >= 10 ? g_cfg.sharpen - 10 : 100) : (g_cfg.sharpen + 10 > 100 ? 0 : g_cfg.sharpen + 10);
        IniPut("Sharpen", g_cfg.sharpen);
        g_artGen++;
        Log("sharpen: %d%%", g_cfg.sharpen);
        OsdStatus();
    }
    if (KeyPressed(VK_F7) && g_cfg.verbose) { g_trace = true; Log("=== trace frame %d", g_frame); return; }
    if (KeyPressed(VK_F8)) {
        g_compare = !g_compare;
        Log("compare (unmodded art and text): %s", g_compare ? "on" : "off");
        OsdShow(g_compare ? L"Compare: original game look (F8 to return)" : L"Compare off: mod active");
    }
    if (KeyPressed(VK_F6)) {
        g_cfg.osd = !g_cfg.osd;
        IniPut("OSD", g_cfg.osd);
        OsdShow(g_cfg.osd ? L"On-screen messages: on" : L"On-screen messages: off", 1800, true);
    }
}
static HRESULT STDMETHODCALLTYPE h_Present(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (g_trace) Log("=== Present");
    if (g_skipping) {
        sync = 0;   // render as fast as possible while fast-forwarding
        if (GetTickCount() - g_skipStart > 20000) StopSkip("time limit");
    }
    { PfScope pf(PF_OSD); DrawOsd(sc); }
    HRESULT hr;
    { PfScope pf(PF_PRESENT); hr = o_Present(sc, sync, flags); }
    // Hitch report: a frame that took far longer than usual, with what the mod did during it.
    {
        static double last = 0;
        static int reports = 0;
        double now = PfNow();
        double ms = last ? now - last : 0;
        last = now;
        if (ms > 120 && !g_skipping && g_frame > 60 && reports < 200) {
            reports++;
            char b[600];
            int n = snprintf(b, sizeof b, "hitch: frame %d took %.0f ms; mod:", g_frame, ms);
            double total = 0;
            for (int k = 0; k < PF_N; k++)
                if (g_pfCount[k] && g_pfMs[k] >= 0.5) {
                    n += snprintf(b + n, sizeof b - n, " %s %.1f ms (x%d),", kPfNames[k], g_pfMs[k], g_pfCount[k]);
                    if (k != PF_PRESENT) total += g_pfMs[k];
                }
            snprintf(b + n, sizeof b - n, " own work %.1f ms, outside mod %.0f ms", total, ms - total - g_pfMs[PF_PRESENT]);
            Log("%s", b);
        }
        memset(g_pfMs, 0, sizeof g_pfMs);
        memset(g_pfCount, 0, sizeof g_pfCount);
    }
    static bool tracing = false;
    if (tracing) { g_trace = false; tracing = false; }
    if (g_trace) tracing = true;
    g_frame++;
    g_bbClearedThisFrame = false;
    g_artBudget = 24;
    Hotkeys();
    {
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        for (auto& d : g_dead) {
            auto it = g_tex.find(d.key);
            if (it != g_tex.end() && it->second->id == d.id) {
                FreeTexInfo(it->second.get());
                g_tex.erase(it);
            }
        }
        g_dead.clear();
    }
    if (g_cfg.verbose && GetTickCount() - g_statT > 5000) {
        g_statT = GetTickCount();
        std::lock_guard<std::recursive_mutex> lk(g_texMx);
        size_t shadows = 0, pages = 0;
        for (auto& kv : g_tex) { shadows += kv.second->art.tex != nullptr; pages += kv.second->page.tex != nullptr; }
        Log("GetDesc calls so far %d", (int)g_getDescCalls);
        Log("frame %d: textures %u, art copies %u (made %d), page copies %u, glyphs %d", g_frame, (unsigned)g_tex.size(),
            (unsigned)shadows, g_statArt, (unsigned)pages, g_statGlyph);
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE h_ResizeBuffers(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl) {
    if (w && h) { g_logW = w; g_logH = h; }
    UINT pw = w, ph = h;
    if (g_cfg.borderless && g_gameWnd) { pw = g_monRect.right - g_monRect.left; ph = g_monRect.bottom - g_monRect.top; }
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
        if (!w || !h) { g_logW = g_physW; g_logH = g_physH; }
        float oldS = g_S;
        ComputeScale();
        if (oldS != g_S) Log("note: internal scale changed after start (render targets keep their size)");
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
    Log("CreateSwapChain: game %ux%u windowed=%d -> %ux%u", d->BufferDesc.Width, d->BufferDesc.Height, d->Windowed, nd.BufferDesc.Width,
        nd.BufferDesc.Height);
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
    if (g_cfg.borderless) f->lpVtbl->MakeWindowAssociation(f, nd.OutputWindow, DXGI_MWA_NO_ALT_ENTER);
    return hr;
}

static void HookDevice(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    g_dev = dev;
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateTexture2D), (void*)h_CreateTexture2D, &o_CreateTexture2D);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreatePixelShader), (void*)h_CreatePixelShader, &o_CreatePixelShader);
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

extern "C" HRESULT WINAPI D3D11CreateDevice(IDXGIAdapter* a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags,
                                            const D3D_FEATURE_LEVEL* fl, UINT nfl, UINT sdk, ID3D11Device** dev,
                                            D3D_FEATURE_LEVEL* outFl, ID3D11DeviceContext** ctx) {
    auto real = (PFN_CreateDevice)GetProcAddress(RealD3D11(), "D3D11CreateDevice");
    HMODULE caller = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)__builtin_return_address(0), &caller);
    bool game = caller && caller == GetModuleHandleA("Mware.dll");
    ID3D11DeviceContext* localCtx = nullptr;
    ID3D11DeviceContext** pc = ctx ? ctx : (game ? &localCtx : nullptr);
    HRESULT hr = real(a, t, sw, flags, fl, nfl, sdk, dev, outFl, pc);
    if (game && SUCCEEDED(hr) && dev && *dev && !g_dev) {
        Log("game device created (flags 0x%x, feature level 0x%x)", flags, outFl ? *outFl : 0);
        HookDevice(*dev, pc ? *pc : nullptr);
        BeginBoot();
        if (ctx && *ctx) *ctx = WrapCtx(*ctx);
    }
    if (localCtx) localCtx->lpVtbl->Release(localCtx);
    return hr;
}
extern "C" HRESULT WINAPI D3D11CreateDeviceAndSwapChain(IDXGIAdapter* a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags,
                                                        const D3D_FEATURE_LEVEL* fl, UINT nfl, UINT sdk,
                                                        const DXGI_SWAP_CHAIN_DESC* sd, IDXGISwapChain** sc,
                                                        ID3D11Device** dev, D3D_FEATURE_LEVEL* outFl, ID3D11DeviceContext** ctx) {
    auto real = (PFN_CreateDeviceAndSwapChain)GetProcAddress(RealD3D11(), "D3D11CreateDeviceAndSwapChain");
    return real(a, t, sw, flags, fl, nfl, sdk, sd, sc, dev, outFl, ctx);
}

// =============================================================================================
// Window: borderless + logical client coordinates for the engine
// =============================================================================================
static bool Borderless() { return g_cfg.borderless && g_gameWnd; }
static void PhysToLogical(LONG& x, LONG& y) {
    if (!Borderless() || !g_logW || g_bbScale <= 0) return;
    x = (LONG)floorf((x - g_bbOffX) / g_bbScale);
    y = (LONG)floorf((y - g_bbOffY) / g_bbScale);
}
static void LogicalToPhys(LONG& x, LONG& y) {
    if (!Borderless() || !g_logW || g_bbScale <= 0) return;
    x = (LONG)lroundf(x * g_bbScale + g_bbOffX);
    y = (LONG)lroundf(y * g_bbScale + g_bbOffY);
}
static decltype(&CreateWindowExA) o_CreateWindowExA;
static HWND WINAPI h_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD style, int x, int y, int w, int h, HWND parent,
                                     HMENU m, HINSTANCE i, LPVOID lp) {
    bool top = !parent && (style & WS_CAPTION) == WS_CAPTION && !g_gameWnd;
    if (top && g_cfg.borderless) {
        typedef BOOL(WINAPI * PFN)(HANDLE);
        if (auto p = (PFN)GetProcAddress(GetModuleHandleA("user32.dll"), "SetThreadDpiAwarenessContext"))
            p((HANDLE)-4);   // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
        g_monRect = PickMonitor();
        style = (style & ~(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX)) | WS_POPUP;
        ex &= ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME);
        x = g_monRect.left; y = g_monRect.top;
        w = g_monRect.right - g_monRect.left; h = g_monRect.bottom - g_monRect.top;
    }
    HWND r = o_CreateWindowExA(ex, cls, name, style, x, y, w, h, parent, m, i, lp);
    if (top) {
        g_gameWnd = r;
        StartIntroSkip();
        Log("game window %p: %s %d,%d %dx%d", r, g_cfg.borderless ? "borderless" : "windowed", x, y, w, h);
    }
    return r;
}
static decltype(&SetWindowPos) o_SetWindowPos;
static BOOL WINAPI h_SetWindowPos(HWND hw, HWND after, int x, int y, int w, int h, UINT f) {
    if (hw == g_gameWnd && Borderless()) {
        x = g_monRect.left; y = g_monRect.top;
        w = g_monRect.right - g_monRect.left; h = g_monRect.bottom - g_monRect.top;
        f |= SWP_FRAMECHANGED;
    }
    return o_SetWindowPos(hw, after, x, y, w, h, f);
}
static decltype(&SetWindowLongA) o_SetWindowLongA;
static LONG WINAPI h_SetWindowLongA(HWND hw, int idx, LONG v) {
    if (hw == g_gameWnd && Borderless()) {
        if (idx == GWL_STYLE) v = (v & ~(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX)) | WS_POPUP;
        if (idx == GWL_EXSTYLE) v &= ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME | WS_EX_TOPMOST);
    }
    return o_SetWindowLongA(hw, idx, v);
}
static decltype(&GetClientRect) o_GetClientRect;
static BOOL WINAPI h_GetClientRect(HWND hw, LPRECT r) {
    BOOL b = o_GetClientRect(hw, r);
    if (b && hw == g_gameWnd && Borderless() && g_logW) { r->left = r->top = 0; r->right = g_logW; r->bottom = g_logH; }
    return b;
}
static decltype(&ScreenToClient) o_ScreenToClient;
static BOOL WINAPI h_ScreenToClient(HWND hw, LPPOINT p) {
    BOOL b = o_ScreenToClient(hw, p);
    if (b && hw == g_gameWnd) PhysToLogical(p->x, p->y);
    return b;
}
static decltype(&ClientToScreen) o_ClientToScreen;
static BOOL WINAPI h_ClientToScreen(HWND hw, LPPOINT p) {
    if (hw == g_gameWnd) LogicalToPhys(p->x, p->y);
    return o_ClientToScreen(hw, p);
}
static void FixMouseMsg(MSG* m) {
    if (m && m->hwnd == g_gameWnd && g_gameWnd) OnGameKeyMessage(m);
    if (!m || m->hwnd != g_gameWnd || !Borderless()) return;
    if ((m->message >= WM_MOUSEFIRST && m->message <= WM_MOUSELAST && m->message != WM_MOUSEWHEEL && m->message != WM_MOUSEHWHEEL)) {
        LONG x = (short)LOWORD(m->lParam), y = (short)HIWORD(m->lParam);
        PhysToLogical(x, y);
        m->lParam = MAKELPARAM((short)x, (short)y);
    }
}
// In its own "fullscreen" mode the engine sizes things from the monitor; report the monitor as the
// game's back buffer size so everything stays consistent with what it renders.
static decltype(&GetSystemMetrics) o_GetSystemMetrics;
static int WINAPI h_GetSystemMetrics(int i) {
    if (Borderless() && g_logW) {
        if (i == SM_CXSCREEN || i == SM_CXFULLSCREEN || i == SM_CXMAXIMIZED || i == SM_CXVIRTUALSCREEN) return g_logW;
        if (i == SM_CYSCREEN || i == SM_CYFULLSCREEN || i == SM_CYMAXIMIZED || i == SM_CYVIRTUALSCREEN) return g_logH;
    }
    return o_GetSystemMetrics(i);
}
static void FakeMonitor(LPMONITORINFO mi) {
    if (!mi || !Borderless() || !g_logW) return;
    mi->rcMonitor = RECT{0, 0, (LONG)g_logW, (LONG)g_logH};
    mi->rcWork = mi->rcMonitor;
}
static decltype(&GetMonitorInfoA) o_GetMonitorInfoA;
static BOOL WINAPI h_GetMonitorInfoA(HMONITOR m, LPMONITORINFO mi) {
    BOOL b = o_GetMonitorInfoA(m, mi);
    if (b) FakeMonitor(mi);
    return b;
}
static decltype(&GetMonitorInfoW) o_GetMonitorInfoW;
static BOOL WINAPI h_GetMonitorInfoW(HMONITOR m, LPMONITORINFO mi) {
    BOOL b = o_GetMonitorInfoW(m, mi);
    if (b) FakeMonitor(mi);
    return b;
}
static decltype(&GetWindowRect) o_GetWindowRect;
static BOOL WINAPI h_GetWindowRect(HWND hw, LPRECT r) {
    BOOL b = o_GetWindowRect(hw, r);
    if (b && hw == g_gameWnd && Borderless() && g_logW) *r = RECT{0, 0, (LONG)g_logW, (LONG)g_logH};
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
// Inline hook (exe has ASLR; addresses are relative to its image base 0x400000)
// =============================================================================================
static void* InlineHook(BYTE* target, int len, const BYTE* expect, void* hook) {
    if (memcmp(target, expect, len)) return nullptr;
    BYTE* tramp = (BYTE*)VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    memcpy(tramp, target, len);
    tramp[len] = 0xE9;
    *(int*)(tramp + len + 1) = (int)(target + len - (tramp + len + 5));
    DWORD old;
    VirtualProtect(target, len, PAGE_EXECUTE_READWRITE, &old);
    target[0] = 0xE9;
    *(int*)(target + 1) = (int)((BYTE*)hook - (target + 5));
    for (int i = 5; i < len; i++) target[i] = 0x90;
    VirtualProtect(target, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, len);
    return tramp;
}


// =============================================================================================
// Boot diagnostics (Verbose=1): what the engine does during the intro
// =============================================================================================
static bool Readable(const void* p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!p || !VirtualQuery(p, &mbi, sizeof mbi)) return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    return (const BYTE*)p + n <= (const BYTE*)mbi.BaseAddress + mbi.RegionSize;
}
static std::string Guess(DWORD v) {
    char b[300];
    const char* p = (const char*)v;
    if (Readable(p, 64)) {
        int i = 0;
        while (i < 60 && p[i] >= 0x20 && p[i] < 0x7f) i++;
        if (i >= 4 && p[i] == 0) { snprintf(b, sizeof b, "\"%.*s\"", i, p); return b; }
        const wchar_t* w = (const wchar_t*)p;
        i = 0;
        while (i < 60 && w[i] >= 0x20 && w[i] < 0x7f) i++;
        if (i >= 4 && w[i] == 0) { std::string s; for (int k = 0; k < i; k++) s += (char)w[k]; snprintf(b, sizeof b, "L\"%s\"", s.c_str()); return b; }
        // MSVC std::string: buf/ptr[16], size, capacity
        DWORD size = *(DWORD*)(p + 16), cap = *(DWORD*)(p + 20);
        if (size > 0 && size < 260 && cap >= size && cap < 100000) {
            const char* d = cap >= 16 ? *(const char**)p : p;
            if (Readable(d, size)) { snprintf(b, sizeof b, "str\"%.*s\"", (int)size, d); return b; }
        }
    }
    snprintf(b, sizeof b, "%08lx", v);
    return b;
}
extern "C" void __cdecl SpyLog(int id, DWORD* esp) {
    std::string a;
    for (int i = 1; i <= 6; i++) { a += Guess(esp[i]); a += " "; }
    Log("SPY %d ret=%08lx ecx-args: %s", id, esp[0], a.c_str());
}
static void* g_spyTramp[4];
#define SPY_STUB(k) \
    extern "C" __attribute__((naked)) void SpyStub##k() { \
        __asm__ volatile("pushal\n pushfl\n lea 36(%%esp), %%eax\n push %%eax\n push $" #k "\n call _SpyLog\n add $8, %%esp\n popfl\n popal\n jmp *%0" ::"m"(g_spyTramp[k])); }
SPY_STUB(0)
SPY_STUB(1)

typedef int(__attribute__((thiscall)) * PFN_FileOpen)(void*, const char*, int);
static PFN_FileOpen o_FileOpen;
static int __attribute__((fastcall)) h_FileOpen(void* self, void*, const char* name, int mode) {
    int r = o_FileOpen(self, name, mode);
    Log("CFile::Open %s mode %d -> %d", name ? name : "(null)", mode, r);
    return r;
}
static decltype(&ShowCursor) o_ShowCursor;
static int WINAPI h_ShowCursor(BOOL b) { int r = o_ShowCursor(b); Log("ShowCursor(%d) -> %d", b, r); return r; }
static decltype(&SetCursor) o_SetCursor;
static HCURSOR WINAPI h_SetCursor(HCURSOR c) { static HCURSOR last = (HCURSOR)-1; if (c != last) { Log("SetCursor(%p)", c); last = c; } return o_SetCursor(c); }
// Squirrel native-call spy: CallNative (0x412AC0) calls the native at 0x412D42: mov eax,[edi+3c]; push esi; call eax
static void* g_nativeRet = nullptr;
static std::unordered_map<std::string, int> g_nativeSeen;
static DWORD g_bootT0 = 0;
extern "C" void __cdecl NativeSpy(BYTE* vm, BYTE* ncl) {
    if (!g_bootT0) g_bootT0 = GetTickCount();
    DWORD el = GetTickCount() - g_bootT0;
    if (el > 90000) return;
    std::string name = "?";
    DWORD type = *(DWORD*)(ncl + 0x40);
    BYTE* str = *(BYTE**)(ncl + 0x44);
    if (type == 0x08000010 && Readable(str, 0x20)) name.assign((const char*)str + 0x1c, *(int*)(str + 0x14) < 64 ? *(int*)(str + 0x14) : 64);
    else { char b[40]; snprintf(b, sizeof b, "fn%08lx", (DWORD)(*(void**)(ncl + 0x3c))); name = b; }
    if (++g_nativeSeen[name] > 3) return;
    Log("NATIVE %6lu ms frame %d: %s", el, g_frame, name.c_str());
}
extern "C" __attribute__((naked)) void NativeStub() {
    __asm__ volatile(
        "pushal\n pushfl\n push %%edi\n push %%esi\n call _NativeSpy\n add $8, %%esp\n popfl\n popal\n"
        "mov 0x3c(%%edi), %%eax\n push %%esi\n call *%%eax\n jmp *%0" ::"m"(g_nativeRet));
}
static decltype(&OutputDebugStringW) o_ODSW;
static void WINAPI h_ODSW(LPCWSTR m) {
    if (m) { char b[512]; WideCharToMultiByte(CP_UTF8, 0, m, -1, b, sizeof b - 1, 0, 0); b[511] = 0; size_t n = strlen(b); while (n && (b[n-1] == 10 || b[n-1] == 13)) b[--n] = 0; Log("ODS frame %d: %s", g_frame, b); }
    o_ODSW(m);
}
static void InstallBootDiag() {
    o_ODSW = (decltype(o_ODSW))PatchIat(GetModuleHandleA(nullptr), "KERNEL32.dll", "OutputDebugStringW", (void*)h_ODSW);
    if (!o_ODSW) o_ODSW = OutputDebugStringW;
    PatchIat(GetModuleHandleA("Mware.dll"), "KERNEL32.dll", "OutputDebugStringW", (void*)h_ODSW);
    PatchIat(GetModuleHandleA("Mware.dll"), "KERNEL32.dll", "OutputDebugStringA", (void*)h_ODSW);
    {
        BYTE* exe = (BYTE*)GetModuleHandleA(nullptr);
        BYTE* site = exe + (0x412D42 - 0x400000);
        static const BYTE kSite[] = {0x8B, 0x47, 0x3C, 0x56, 0xFF, 0xD0};
        if (!memcmp(site, kSite, 6)) {
            g_nativeRet = site + 6;
            DWORD old;
            VirtualProtect(site, 6, PAGE_EXECUTE_READWRITE, &old);
            site[0] = 0xE9; *(int*)(site + 1) = (int)((BYTE*)NativeStub - (site + 5)); site[5] = 0x90;
            VirtualProtect(site, 6, old, &old);
            Log("native spy installed");
        }
    }
    o_ShowCursor = (decltype(o_ShowCursor))PatchIat(GetModuleHandleA(nullptr), "USER32.dll", "ShowCursor", (void*)h_ShowCursor);
    o_SetCursor = (decltype(o_SetCursor))PatchIat(GetModuleHandleA(nullptr), "USER32.dll", "SetCursor", (void*)h_SetCursor);
    BYTE* exe = (BYTE*)GetModuleHandleA(nullptr);
    o_FileOpen = (PFN_FileOpen)PatchIat((HMODULE)exe, "Mware.dll", "?Open@CFile@Mware@@QAEHPBDW4eFileOpenMode@2@@Z", (void*)h_FileOpen);
    static const BYTE kCreateMovie[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
    g_spyTramp[0] = InlineHook(exe + (0x5079B0 - 0x400000), 5, kCreateMovie, (void*)SpyStub0);
    Log("boot diag: file open hook %s, createMovie spy %s", o_FileOpen ? "ok" : "no", g_spyTramp[0] ? "ok" : "no");
}

static decltype(&ReadFile) o_ReadFile = nullptr;
static BOOL WINAPI h_ReadFile(HANDLE f, LPVOID b, DWORD n, LPDWORD rd, LPOVERLAPPED ov) {
    PfScope pf(PF_FILE);
    return o_ReadFile(f, b, n, rd, ov);
}
static void InstallHooks() {
    HMODULE mw = GetModuleHandleA("Mware.dll");
    if (!mw) { Log("Mware.dll not loaded - nothing hooked"); return; }
#define IAT(dll, fn) o_##fn = (decltype(o_##fn))PatchIat(mw, dll, #fn, (void*)h_##fn); if (!o_##fn) Log("import %s not found", #fn);
    IAT("USER32.dll", CreateWindowExA)
    IAT("USER32.dll", SetWindowPos)
    IAT("USER32.dll", SetWindowLongA)
    IAT("USER32.dll", GetClientRect)
    IAT("USER32.dll", ScreenToClient)
    IAT("USER32.dll", ClientToScreen)
    IAT("USER32.dll", PeekMessageA)
    IAT("USER32.dll", GetSystemMetrics)
    IAT("USER32.dll", GetMonitorInfoA)
    IAT("USER32.dll", GetMonitorInfoW)
    IAT("USER32.dll", GetWindowRect)
    IAT("GDI32.dll", GetGlyphOutlineW)
#undef IAT
    o_GetMessageA = (decltype(o_GetMessageA))PatchIat(mw, "USER32.dll", "GetMessageA", (void*)h_GetMessageA);
    if (g_cfg.verbose) InstallBootDiag();
    {   // engine clock (fast-forward for the intro skip)
        HMODULE exeM = GetModuleHandleA(nullptr);
        for (HMODULE m : {exeM, mw}) {
            PatchIat(m, "KERNEL32.dll", "QueryPerformanceCounter", (void*)h_QueryPerformanceCounter);
            PatchIat(m, "KERNEL32.dll", "GetTickCount", (void*)h_GetTickCount);
            PatchIat(m, "WINMM.dll", "timeGetTime", (void*)h_timeGetTime);
            PatchIat(m, "USER32.dll", "GetMessageTime", (void*)h_GetMessageTime);
            if (!o_ReadFile) o_ReadFile = &ReadFile;
            PatchIat(m, "KERNEL32.dll", "ReadFile", (void*)h_ReadFile);
        }
        // Squirrel binding for isButtonDown (first call = the title menu waits for input)
        static const BYTE kIsButtonDown[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8};
        o_IsButtonDown = (PFN_SqNative)InlineHook((BYTE*)exeM + (0x4F5D40 - 0x400000), sizeof kIsButtonDown, kIsButtonDown, (void*)h_IsButtonDown);
        if (!o_IsButtonDown) { Log("isButtonDown not found (different game version?) - intro skip off"); g_cfg.skipIntro = 0; }
    }

    if (g_cfg.nativeText) {
        BYTE* exe = (BYTE*)GetModuleHandleA(nullptr);
        static const BYTE kGlyphCache[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8};   // push ebp; mov ebp,esp; and esp,-8
        o_GlyphCache = (PFN_GlyphCache)InlineHook(exe + (0x4A3AF0 - 0x400000), sizeof kGlyphCache, kGlyphCache, (void*)h_GlyphCache);
        if (!o_GlyphCache) { Log("glyph cache function not found (different game version?) - native text off"); g_cfg.nativeText = 0; }
    }
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        InitDir(inst);
        LoadConfig();
        LogOpen("MuramasaUpscale.log");
        char exe[MAX_PATH];
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        Log("MuramasaUpscale loaded into %s", exe);
        Log("config: Borderless=%d RenderScale=%d NativeText=%d ArtFilter=%d Sharpen=%d Monitor=%d", g_cfg.borderless,
            g_cfg.renderScale, g_cfg.nativeText, g_cfg.artFilter, g_cfg.sharpen, g_cfg.monitor);
        ResolveForwards();
        InitializeCriticalSection(&g_timeCs);
        { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpcFreq = f.QuadPart; }
        InstallHooks();
        CloseHandle(CreateThread(nullptr, 0, ShaderThread, nullptr, 0, nullptr));
    }
    return TRUE;
}
