// RewriteUpscale - d3d9.dll proxy for Rewrite+ (SiglusEngine, Steam EN build).
//
// Siglus composes every frame into 1280x720 render targets and then stretches the result to the
// window with one shader draw. This proxy:
//   * enlarges those render targets to the screen size (x3 at 4K), so the whole 2D composition is
//     drawn at native resolution, and binds Lanczos/FSR-upscaled copies of the 2D art;
//   * re-renders every text character with the engine's own glyph function at 3x font size
//     (GDI GetGlyphOutlineW), so text is real 4K text;
//   * hides the harmless "image/movie file not found" message boxes the game shows at start-up;
//   * fast-forwards the start-up logos.
// Everything else is passed straight through to the real d3d9.dll.
#include <initguid.h>
#include <windows.h>
#include <wincodec.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include <algorithm>
#include <unordered_map>
#include <vector>
#include <string>
#include <memory>
using std::min;
using std::max;
#include "d3d9_base.h"
#include "shaders_gen.h"

// ------------------------------------------------------------------ config / log
static char g_dir[MAX_PATH];
static char g_iniPath[MAX_PATH];
static FILE* g_log;

static void Log(const char* fmt, ...) {
    if (!g_log) {
        char p[MAX_PATH];
        sprintf(p, "%sRewriteUpscale.log", g_dir);
        g_log = fopen(p, "w");
        if (!g_log) return;
    }
    va_list a;
    va_start(a, fmt);
    vfprintf(g_log, fmt, a);
    va_end(a);
    fputc('\n', g_log);
    fflush(g_log);
}

// ---- lightweight profiler (milliseconds accumulated per stage, logged every 2 s)
static double g_prof[8];
static const char* kProfNames[8] = {"charSprite", "glyph1x3x", "uploadMatch", "shadowFor", "renderShadow", "fillGlyph", "present", "frameGap"};
static double NowMs() {
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart * 1000.0 / f.QuadPart;
}
struct Prof {
    int i; double t;
    explicit Prof(int idx) : i(idx), t(NowMs()) {}
    ~Prof() { g_prof[i] += NowMs() - t; }
};

enum Mode { M_GAME = 0, M_NEAREST, M_BILINEAR, M_CATMULL, M_LANCZOS2, M_LANCZOS3, M_FSR, M_COUNT };
static const char* kModeNames[M_COUNT] = {
    "Game default (no mod)", "Nearest neighbour", "Bilinear", "Bicubic (Catmull-Rom)",
    "Lanczos-2", "Lanczos-3", "AMD FSR 1.0 (EASU + RCAS)",
};

struct Config {
    int mode = M_FSR;
    int sharpen = 50;          // 0..100 (%), applied through RCAS
    int sharpenNonFsr = 0;     // 1 = also sharpen non-FSR modes
    int fpsLimit = 165;        // frame rate cap (0 = off)
    int fpsLog = 0;            // 1 = log the measured frame rate every 2 s
    int aniso = 16;            // anisotropic filtering level for textures (1 = off)
    int uiText = 1;            // 1 = crisp-edge filter for small wide UI images (labels, buttons)
    int baseW = 1280, baseH = 720;
    int dpiAware = 1;
    int osd = 1;
    int keyMode = VK_F9, keySharpen = VK_F10, keyCompare = VK_F8, keyShot = VK_F12;
    int shotHeight = 1080;     // screenshot height: 720, 1080, or 0 = full screen resolution
    int shotClipboard = 1;     // also copy screenshots to the clipboard
    int shotNotify = 1;        // show the screenshot message even when OSD=0
    char shotFolder[MAX_PATH] = "";   // empty = Pictures\\Rewrite+
    int renderScale = 1;       // 1 = render the game internally at the screen resolution
    int shadowBudgetMB = 3000; // VRAM budget for upscaled copies of the 2D art
    int nativeText = 1;        // re-render text glyphs at the render scale from the game's font
    int hideMissing = 1;       // hide the "image/movie file not found" message boxes
    int introSpeed = 10;       // fast-forward the start-up logos this many times (1 = off)
} g_cfg;

static int IniInt(const char* key, int def) { return GetPrivateProfileIntA("Upscale", key, def, g_iniPath); }
static void IniPut(const char* key, int v) {
    char b[32];
    sprintf(b, "%d", v);
    WritePrivateProfileStringA("Upscale", key, b, g_iniPath);
}

static void LoadConfig() {
    if (GetFileAttributesA(g_iniPath) == INVALID_FILE_ATTRIBUTES) {
        FILE* f = fopen(g_iniPath, "w");
        if (f) {
            fputs("; RewriteUpscale settings. Changed live with the hotkeys and saved automatically.\n"
                  "[Upscale]\n"
                  "; 0=Game default, 1=Nearest, 2=Bilinear, 3=Bicubic (Catmull-Rom), 4=Lanczos-2, 5=Lanczos-3, 6=FSR 1.0\n"
                  "Mode=6\n"
                  "; Sharpening strength 0-100 (FSR's RCAS pass)\n"
                  "Sharpen=50\n"
                  "; 1 = also apply the sharpening pass to the non-FSR modes\n"
                  "SharpenAllModes=0\n"
                  "; 1 = crisp-edge filter for labels and buttons with words painted in (4K mode)\n"
                  "UiTextFilter=1\n"
                  "; Anisotropic texture filtering for the 3D scenes (1 = off, up to 16)\n"
                  "Anisotropic=16\n"
                  "; Frame rate cap (0 = off). Menus and text otherwise run at hundreds of FPS for no benefit\n"
                  "FpsLimit=165\n"
                  "; 1 = make the game DPI-aware so Windows display scaling doesn't blur it a second time\n"
                  "DpiAware=1\n"
                  "; 1 = show the on-screen message when switching modes\n"
                  "OSD=1\n"
                  "; 1 = render 3D, text and UI internally at your screen resolution (true 4K on a 4K screen)\n"
                  "RenderScale=1\n"
                  "; VRAM (MB) for the upscaled copies of 2D art used by RenderScale\n"
                  "ShadowBudgetMB=3000\n"
                  "; Game's internal resolution\n"
                  "BaseWidth=1280\nBaseHeight=720\n"
                  "; Hotkeys (Windows virtual-key codes): 119=F8, 120=F9, 121=F10. 123=F12.\n"
                  "KeyMode=120\nKeySharpen=121\nKeyCompare=119\n"
                  "; Screenshot key (123=F12): saves a PNG and copies it to the clipboard\n"
                  "KeyScreenshot=123\n"
                  "; Screenshot height: 1080, 720, or 0 = your full screen resolution (e.g. 4K)\n"
                  "ScreenshotSize=1080\n"
                  "; Folder for screenshots (empty = Pictures\\Rewrite+)\n"
                  "ScreenshotFolder=\n"
                  "; 1 = also copy each screenshot to the clipboard\n"
                  "ScreenshotClipboard=1\n"
                  "; 1 = show the screenshot message even when OSD=0\n"
                  "ScreenshotNotify=1\n", f);
            fclose(f);
        }
    }
    g_cfg.mode = IniInt("Mode", M_FSR);
    if (g_cfg.mode < 0 || g_cfg.mode >= M_COUNT) g_cfg.mode = M_FSR;
    g_cfg.sharpen = IniInt("Sharpen", 50);
    if (g_cfg.sharpen < 0) g_cfg.sharpen = 0;
    if (g_cfg.sharpen > 100) g_cfg.sharpen = 100;
    g_cfg.sharpenNonFsr = IniInt("SharpenAllModes", 0);
    g_cfg.uiText = IniInt("UiTextFilter", 1);
    g_cfg.aniso = IniInt("Anisotropic", 16);
    g_cfg.fpsLimit = IniInt("FpsLimit", 165);
    g_cfg.fpsLog = IniInt("FpsLog", 0);
    if (g_cfg.fpsLimit < 0) g_cfg.fpsLimit = 0;
    if (g_cfg.aniso > 16) g_cfg.aniso = 16;
    g_cfg.dpiAware = IniInt("DpiAware", 1);
    g_cfg.osd = IniInt("OSD", 1);
    g_cfg.baseW = IniInt("BaseWidth", 1280);
    g_cfg.baseH = IniInt("BaseHeight", 720);
    g_cfg.keyMode = IniInt("KeyMode", VK_F9);
    g_cfg.keySharpen = IniInt("KeySharpen", VK_F10);
    g_cfg.keyCompare = IniInt("KeyCompare", VK_F8);
    g_cfg.keyShot = IniInt("KeyScreenshot", VK_F12);
    g_cfg.shotHeight = IniInt("ScreenshotSize", 1080);
    g_cfg.shotClipboard = IniInt("ScreenshotClipboard", 1);
    g_cfg.shotNotify = IniInt("ScreenshotNotify", 1);
    GetPrivateProfileStringA("Upscale", "ScreenshotFolder", "", g_cfg.shotFolder, MAX_PATH, g_iniPath);
    g_cfg.renderScale = IniInt("RenderScale", 1);
    g_cfg.shadowBudgetMB = IniInt("ShadowBudgetMB", 3000);
    g_cfg.nativeText = IniInt("NativeText", 1);
    g_cfg.hideMissing = IniInt("HideMissingFileErrors", 1);
    g_cfg.introSpeed = IniInt("IntroSpeed", 10);
    if (g_cfg.introSpeed < 1) g_cfg.introSpeed = 1;
    if (g_cfg.introSpeed > 30) g_cfg.introSpeed = 30;
    // Keys added after the first release: append them to an existing ini, keeping the user's values.
    static const struct { const char* key; const char* comment; int def; } kAdded[] = {
        {"NativeText", "; 1 = draw text natively at 4K (re-rendered from the font at 3x)", 1},
        {"HideMissingFileErrors", "; 1 = hide the harmless \"image/movie file not found\" pop-ups at start-up", 1},
        {"IntroSpeed", "; Fast-forward the start-up logos this many times (1 = off). Any click or key ends it", 10},
    };
    for (auto& k : kAdded) {
        char v[16];
        if (GetPrivateProfileStringA("Upscale", k.key, "", v, sizeof v, g_iniPath) == 0) {
            FILE* f = fopen(g_iniPath, "a");
            if (f) { fprintf(f, "%s\n%s=%d\n", k.comment, k.key, k.def); fclose(f); }
        }
    }
}

// ------------------------------------------------------------------ shader compile
// Shaders are compiled from the embedded HLSL by d3dcompiler_47. Compiling the bigger ones takes
// hundreds of ms, so every variant is compiled on a background thread at startup and the bytecode
// is kept in RewriteUpscale_shaders.cache (invalidated automatically when the HLSL changes).
typedef HRESULT(WINAPI* PFN_D3DCompile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR,
                                        LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
typedef HRESULT(WINAPI* PFN_D3DCreateBlob)(SIZE_T, ID3DBlob**);
static PFN_D3DCompile g_compile;
static PFN_D3DCreateBlob g_createBlob;
static CRITICAL_SECTION g_shaderCs;
static std::unordered_map<std::string, std::vector<BYTE>> g_shaderBlobs;
static bool g_shaderCacheDirty;

static bool LoadCompiler() {
    if (g_compile && g_createBlob) return true;
    HMODULE h = LoadLibraryA("d3dcompiler_47.dll");
    if (h) {
        g_compile = (PFN_D3DCompile)GetProcAddress(h, "D3DCompile");
        g_createBlob = (PFN_D3DCreateBlob)GetProcAddress(h, "D3DCreateBlob");
    }
    if (!g_compile || !g_createBlob) { Log("ERROR: d3dcompiler_47.dll not available"); return false; }
    return true;
}
static std::string ShaderKey(const char* entry, const char* profile, int mode, int art, int sharpen) {
    char k[96];
    sprintf(k, "%s|%s|%d|%d|%d", entry, profile, mode, art, sharpen);
    return k;
}
static unsigned long long SourceHash() {
    unsigned long long x = 1469598103934665603ULL;
    for (const char* c = kShaderSource; *c; c++) { x ^= (BYTE)*c; x *= 1099511628211ULL; }
    return x;
}
static bool CompileToBytes(const char* entry, const char* profile, int mode, int art, int sharpen, std::vector<BYTE>& out) {
    if (!LoadCompiler()) return false;
    char m[16], a[16], sh[16];
    sprintf(m, "%d", mode);
    sprintf(a, "%d", art);
    sprintf(sh, "%d", sharpen);
    D3D_SHADER_MACRO defs[] = {{"MODE", m}, {"ART", a}, {"SHARPEN", sh}, {nullptr, nullptr}};
    ID3DBlob *code = nullptr, *err = nullptr;
    DWORD t0 = GetTickCount();
    HRESULT hr = g_compile(kShaderSource, strlen(kShaderSource), "shaders.hlsl", defs, nullptr, entry, profile,
                           D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        Log("ERROR compiling %s mode %d art %d: %s", entry, mode, art, err ? (const char*)err->GetBufferPointer() : "?");
        if (err) err->Release();
        return false;
    }
    if (err) err->Release();
    out.assign((BYTE*)code->GetBufferPointer(), (BYTE*)code->GetBufferPointer() + code->GetBufferSize());
    code->Release();
    DWORD ms = GetTickCount() - t0;
    if (ms > 50) Log("Compiled shader %s mode %d art %d sharpen %d in %lu ms", entry, mode, art, sharpen, ms);
    return true;
}
static void ShaderCachePath(char* p) { sprintf(p, "%sRewriteUpscale_shaders.cache", g_dir); }
static void LoadShaderCache() {
    char p[MAX_PATH];
    ShaderCachePath(p);
    FILE* f = fopen(p, "rb");
    if (!f) return;
    char magic[8];
    unsigned long long h = 0;
    int n = 0;
    if (fread(magic, 1, 8, f) == 8 && !memcmp(magic, "RUSHADR1", 8) && fread(&h, 8, 1, f) == 1 && h == SourceHash()) {
        for (;;) {
            unsigned short kl;
            unsigned int bl;
            if (fread(&kl, 2, 1, f) != 1 || kl > 200) break;
            std::string k(kl, 0);
            if (fread(&k[0], 1, kl, f) != kl || fread(&bl, 4, 1, f) != 1 || bl > (1u << 20)) break;
            std::vector<BYTE> b(bl);
            if (fread(b.data(), 1, bl, f) != bl) break;
            EnterCriticalSection(&g_shaderCs);
            g_shaderBlobs[k] = std::move(b);
            LeaveCriticalSection(&g_shaderCs);
            n++;
        }
    }
    fclose(f);
    if (n) Log("Shader cache: %d compiled shaders loaded", n);
}
static void SaveShaderCache() {
    char p[MAX_PATH];
    ShaderCachePath(p);
    FILE* f = fopen(p, "wb");
    if (!f) return;
    unsigned long long h = SourceHash();
    fwrite("RUSHADR1", 1, 8, f);
    fwrite(&h, 8, 1, f);
    EnterCriticalSection(&g_shaderCs);
    for (auto& kv : g_shaderBlobs) {
        unsigned short kl = (unsigned short)kv.first.size();
        unsigned int bl = (unsigned int)kv.second.size();
        fwrite(&kl, 2, 1, f);
        fwrite(kv.first.data(), 1, kl, f);
        fwrite(&bl, 4, 1, f);
        fwrite(kv.second.data(), 1, bl, f);
    }
    g_shaderCacheDirty = false;
    LeaveCriticalSection(&g_shaderCs);
    fclose(f);
}
static bool GetShaderBytes(const char* entry, const char* profile, int mode, int art, int sharpen, std::vector<BYTE>& out) {
    std::string k = ShaderKey(entry, profile, mode, art, sharpen);
    EnterCriticalSection(&g_shaderCs);
    auto it = g_shaderBlobs.find(k);
    bool have = it != g_shaderBlobs.end();
    if (have) out = it->second;
    LeaveCriticalSection(&g_shaderCs);
    if (have) return true;
    if (!CompileToBytes(entry, profile, mode, art, sharpen, out)) return false;
    EnterCriticalSection(&g_shaderCs);
    g_shaderBlobs[k] = out;
    g_shaderCacheDirty = true;
    LeaveCriticalSection(&g_shaderCs);
    return true;
}
static ID3DBlob* CompileShaderDefs(const char* entry, const char* profile, int mode, int art, int sharpen) {
    std::vector<BYTE> b;
    if (!GetShaderBytes(entry, profile, mode, art, sharpen, b) || !LoadCompiler()) return nullptr;
    ID3DBlob* blob = nullptr;
    if (FAILED(g_createBlob(b.size(), &blob)) || !blob) return nullptr;
    memcpy(blob->GetBufferPointer(), b.data(), b.size());
    return blob;
}
static ID3DBlob* CompileShader(const char* entry, const char* profile, int mode) {
    return CompileShaderDefs(entry, profile, mode, 0, 0);
}
static DWORD WINAPI PrecompileThread(LPVOID) {
    LoadShaderCache();
    std::vector<BYTE> tmp;
    GetShaderBytes("VS_MAIN", "vs_3_0", 0, 0, 0, tmp);
    for (int m : {6, 100, 200, 1, 2, 3, 4, 5}) GetShaderBytes("PS_MAIN", "ps_3_0", m, 0, 0, tmp);
    for (int sh = 1; sh >= 0; sh--)
        for (int art : {6, 4, 5, 3, 2, 1}) GetShaderBytes("PS_MAIN", "ps_3_0", 300, art, sh, tmp);
    GetShaderBytes("PS_MAIN", "ps_3_0", 300, 7, 0, tmp);   // UI text filter
    if (g_shaderCacheDirty) SaveShaderCache();
    Log("Shader precompile finished");
    return 0;
}
static void StartPrecompile() {
    static bool started;
    if (started) return;
    started = true;
    HANDLE t = CreateThread(nullptr, 0, PrecompileThread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}

// ------------------------------------------------------------------ hotkeys
// Small lock-free ring of key events: low 16 bits = virtual key, bit 16 = shift held.
static volatile LONG g_keyQueue[16];
static volatile LONG g_keyHead, g_keyTail;
static WNDPROC g_origWndProc;
static HWND g_hookedWnd;

static void PushKeyEvent(LONG ev) {
    LONG h = g_keyHead;
    if (((h + 1) & 15) == (g_keyTail & 15)) return;   // full: drop
    g_keyQueue[h & 15] = ev;
    InterlockedExchange(&g_keyHead, (h + 1) & 15);
}
static LONG TakeKeyEvent() {
    LONG t = g_keyTail;
    if (t == g_keyHead) return 0;
    LONG ev = g_keyQueue[t & 15];
    InterlockedExchange(&g_keyTail, (t + 1) & 15);
    return ev;
}

static void StopIntroWarp(const char* why);
static LRESULT CALLBACK HotkeyWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MOUSEWHEEL || msg == WM_KEYDOWN) StopIntroWarp("user input");
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP) {
        int vk = (int)wp;
        if (vk == g_cfg.keyMode || vk == g_cfg.keySharpen || vk == g_cfg.keyCompare || vk == g_cfg.keyShot) {
            bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
            bool repeat = (lp & (1 << 30)) != 0;
            if (down && !repeat) PushKeyEvent(vk | ((GetKeyState(VK_SHIFT) & 0x8000) ? 0x10000 : 0));
            return 0;   // our keys: don't pass them on to the game
        }
    }
    return CallWindowProcA(g_origWndProc, h, msg, wp, lp);
}

static void HookWindow(HWND h) {
    if (!h || h == g_hookedWnd) return;
    if (g_hookedWnd && g_origWndProc && IsWindow(g_hookedWnd))
        SetWindowLongPtrA(g_hookedWnd, GWLP_WNDPROC, (LONG_PTR)g_origWndProc);
    g_origWndProc = (WNDPROC)SetWindowLongPtrA(h, GWLP_WNDPROC, (LONG_PTR)HotkeyWndProc);
    g_hookedWnd = g_origWndProc ? h : nullptr;
    Log("Hotkeys attached to window %p", h);
}

// ------------------------------------------------------------------ hi-res pipeline registry
// The game's screen-sized render targets are created S times larger (S = screen / 720p) so
// the 3D scene and the 2D composition render natively at the display resolution. Ordinary
// art/text textures (managed pool) get an S-times upscaled "shadow" copy that is bound in
// their place whenever the game draws them into one of those enlarged targets.
enum ResKind { RK_SCALED_TEX = 1, RK_SCALED_SURF = 2, RK_ART = 3 };
struct ResInfo {
    int kind;
    UINT w, h;                          // the size the game asked for
    IDirect3DTexture9* shadow = nullptr; // RK_ART: upscaled copy (default pool)
    bool dirty = true;
    DWORD lastUse = 0;
    UINT bytes = 0;
    std::shared_ptr<struct HiresGlyph> glyph;   // RK_ART: native hi-res text for this texture
    bool shadowIsGlyph = false;
    bool contentDirty = true;                   // the game wrote new pixels (vs. only a filter change)
};
static CRITICAL_SECTION g_cs;
static std::unordered_map<void*, ResInfo> g_res;
static std::vector<IUnknown*> g_pendingRelease;   // shadows whose owner died (released on the render thread)
static unsigned long long g_shadowBytes;

struct Lock {
    Lock() { EnterCriticalSection(&g_cs); }
    ~Lock() { LeaveCriticalSection(&g_cs); }
};

// Attached to each tracked resource via SetPrivateData(D3DSPD_IUNKNOWN); the runtime releases it
// when the resource is destroyed, which tells us to forget the resource.
DEFINE_GUID(GUID_RewriteUpscaleTracker, 0x5a1c3e90, 0x7d2b, 0x4c61, 0x9f, 0x3a, 0x21, 0x8e, 0x44, 0x0b, 0x7c, 0x19);
class Tracker : public IUnknown {
    LONG refs = 1;
    void* key;
public:
    explicit Tracker(void* k) : key(k) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown) { AddRef(); *ppv = this; return S_OK; }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&refs);
        if (r == 0) {
            {
                Lock l;
                auto it = g_res.find(key);
                if (it != g_res.end()) {
                    if (it->second.shadow) {
                        g_pendingRelease.push_back(it->second.shadow);
                        g_shadowBytes -= it->second.bytes;
                    }
                    g_res.erase(it);
                }
            }
            delete this;
        }
        return r;
    }
};

static void TrackResource(IDirect3DResource9* r, const ResInfo& info) {
    {
        Lock l;
        g_res[r] = info;
    }
    Tracker* t = new Tracker(r);
    r->SetPrivateData(GUID_RewriteUpscaleTracker, (IUnknown*)t, sizeof(IUnknown*), D3DSPD_IUNKNOWN);
    t->Release();   // the resource now holds the only reference
}

static void MarkDirty(void* tex) {
    Lock l;
    auto it = g_res.find(tex);
    if (it != g_res.end() && it->second.kind == RK_ART) it->second.dirty = it->second.contentDirty = true;
}

// --- vtable hooks so we notice when the game writes new pixels into a texture
typedef HRESULT(STDMETHODCALLTYPE* PFN_TexUnlock)(IDirect3DTexture9*, UINT);
typedef HRESULT(STDMETHODCALLTYPE* PFN_TexDirty)(IDirect3DTexture9*, const RECT*);
typedef HRESULT(STDMETHODCALLTYPE* PFN_SurfUnlock)(IDirect3DSurface9*);
typedef HRESULT(STDMETHODCALLTYPE* PFN_SurfReleaseDC)(IDirect3DSurface9*, HDC);
static PFN_TexUnlock o_TexUnlock;
static PFN_TexDirty o_TexDirty;
static PFN_SurfUnlock o_SurfUnlock;
static PFN_SurfReleaseDC o_SurfReleaseDC;

static inline void CheckGlyphUpload(IDirect3DTexture9*) {}
static HRESULT STDMETHODCALLTYPE Hook_TexUnlock(IDirect3DTexture9* t, UINT level) {
    HRESULT hr = o_TexUnlock(t, level);
    MarkDirty(t);
    CheckGlyphUpload(t);
    return hr;
}
static HRESULT STDMETHODCALLTYPE Hook_TexDirty(IDirect3DTexture9* t, const RECT* r) {
    HRESULT hr = o_TexDirty(t, r);
    MarkDirty(t);
    return hr;
}
static void MarkSurfaceContainerDirty(IDirect3DSurface9* s) {
    IDirect3DTexture9* c = nullptr;
    if (SUCCEEDED(s->GetContainer(IID_IDirect3DTexture9, (void**)&c)) && c) {
        MarkDirty(c);
        CheckGlyphUpload(c);
        c->Release();
    }
}
static HRESULT STDMETHODCALLTYPE Hook_SurfUnlock(IDirect3DSurface9* s) {
    HRESULT hr = o_SurfUnlock(s);
    MarkSurfaceContainerDirty(s);
    return hr;
}
static HRESULT STDMETHODCALLTYPE Hook_SurfReleaseDC(IDirect3DSurface9* s, HDC dc) {
    HRESULT hr = o_SurfReleaseDC(s, dc);
    MarkSurfaceContainerDirty(s);
    return hr;
}

template <typename T>
static void PatchVtable(void* obj, int slot, void* hook, T* orig) {
    void** vt = *(void***)obj;
    if (vt[slot] == hook) return;
    if (*orig && (void*)*orig != vt[slot]) {
        // A second class with its own vtable: one saved original can't serve both, so leave it alone.
        Log("NOTE: vtable slot %d of another object class not hooked", slot);
        return;
    }
    DWORD old;
    if (!VirtualProtect(&vt[slot], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return;
    *orig = (T)vt[slot];
    vt[slot] = hook;
    VirtualProtect(&vt[slot], sizeof(void*), old, &old);
}

// --- size virtualisation: the enlarged render targets report the size the game asked for.
// Siglus computes its sprite vertices in clip space on the CPU from the target's GetDesc() size,
// so it must keep seeing 1280x720. Calls made by this DLL itself still get the real size.
typedef HRESULT(STDMETHODCALLTYPE* PFN_TexGetLevelDesc)(IDirect3DTexture9*, UINT, D3DSURFACE_DESC*);
typedef HRESULT(STDMETHODCALLTYPE* PFN_SurfGetDesc)(IDirect3DSurface9*, D3DSURFACE_DESC*);
static PFN_TexGetLevelDesc o_TexGetLevelDesc;
static PFN_SurfGetDesc o_SurfGetDesc;
static BYTE *g_selfLo, *g_selfHi;
static bool FromSelf(void* ret) { return (BYTE*)ret >= g_selfLo && (BYTE*)ret < g_selfHi; }
static bool LogicalSize(void* res, UINT level, UINT& w, UINT& h) {
    Lock l;
    auto it = g_res.find(res);
    if (it == g_res.end() || (it->second.kind != RK_SCALED_TEX && it->second.kind != RK_SCALED_SURF)) return false;
    w = max(1u, it->second.w >> level);
    h = max(1u, it->second.h >> level);
    return true;
}
static HRESULT STDMETHODCALLTYPE Hook_TexGetLevelDesc(IDirect3DTexture9* t, UINT level, D3DSURFACE_DESC* d) {
    HRESULT hr = o_TexGetLevelDesc(t, level, d);
    UINT w, h;
    if (SUCCEEDED(hr) && d && !FromSelf(__builtin_return_address(0)) && LogicalSize(t, level, w, h)) { d->Width = w; d->Height = h; }
    return hr;
}
static HRESULT STDMETHODCALLTYPE Hook_SurfGetDesc(IDirect3DSurface9* s, D3DSURFACE_DESC* d) {
    HRESULT hr = o_SurfGetDesc(s, d);
    if (FAILED(hr) || !d || FromSelf(__builtin_return_address(0)) || !(d->Usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)))
        return hr;
    UINT w, h;
    if (LogicalSize(s, 0, w, h)) { d->Width = w; d->Height = h; return hr; }
    IDirect3DTexture9* c = nullptr;
    if (SUCCEEDED(s->GetContainer(IID_IDirect3DTexture9, (void**)&c)) && c) {
        if (LogicalSize(c, 0, w, h)) { d->Width = w; d->Height = h; }
        c->Release();
    }
    return hr;
}
static void HookDescFor(IDirect3DResource9* r, bool isTexture) {
    if (!g_selfLo) {
        MEMORY_BASIC_INFORMATION mb;
        VirtualQuery((void*)&HookDescFor, &mb, sizeof mb);
        g_selfLo = (BYTE*)mb.AllocationBase;
        auto nt = (IMAGE_NT_HEADERS*)(g_selfLo + ((IMAGE_DOS_HEADER*)g_selfLo)->e_lfanew);
        g_selfHi = g_selfLo + nt->OptionalHeader.SizeOfImage;
    }
    if (isTexture) {
        PatchVtable(r, 17, (void*)Hook_TexGetLevelDesc, &o_TexGetLevelDesc);
        IDirect3DSurface9* s = nullptr;
        if (SUCCEEDED(((IDirect3DTexture9*)r)->GetSurfaceLevel(0, &s)) && s) {
            PatchVtable(s, 12, (void*)Hook_SurfGetDesc, &o_SurfGetDesc);
            s->Release();
        }
    } else {
        PatchVtable(r, 12, (void*)Hook_SurfGetDesc, &o_SurfGetDesc);
    }
}

static void InstallTextureHooks(IDirect3DDevice9* dev) {
    IDirect3DTexture9* t = nullptr;
    if (FAILED(dev->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, nullptr)) || !t) return;
    // IDirect3DTexture9: 17 GetLevelDesc, 18 GetSurfaceLevel, 19 LockRect, 20 UnlockRect, 21 AddDirtyRect
    PatchVtable(t, 20, (void*)Hook_TexUnlock, &o_TexUnlock);
    PatchVtable(t, 21, (void*)Hook_TexDirty, &o_TexDirty);
    IDirect3DSurface9* s = nullptr;
    if (SUCCEEDED(t->GetSurfaceLevel(0, &s)) && s) {
        // IDirect3DSurface9: 13 LockRect, 14 UnlockRect, 15 GetDC, 16 ReleaseDC
        PatchVtable(s, 14, (void*)Hook_SurfUnlock, &o_SurfUnlock);
        PatchVtable(s, 16, (void*)Hook_SurfReleaseDC, &o_SurfReleaseDC);
        s->Release();
    }
    t->Release();
    Log("Texture upload hooks installed");
}

// ------------------------------------------------------------------ hooks into SiglusEngine_SteamEN.exe
// The exe uses ASLR: addresses below are virtual addresses for the preferred base 0x400000 and are
// rebased at runtime. Every inline hook checks the exact original bytes first and skips itself on
// a mismatch, so another build of the game just runs without that feature instead of crashing.
static BYTE* ExeVA(DWORD va) { return (BYTE*)GetModuleHandleA(nullptr) + (va - 0x400000); }

static void* InlineHook(BYTE* target, int len, const BYTE* expect, void* hook) {
    if (memcmp(target, expect, len)) return nullptr;
    BYTE* tramp = (BYTE*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return nullptr;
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

static void* PatchIat(HMODULE mod, const char* dll, const char* func, void* hook) {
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
            if (!VirtualProtect(&addrs->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) return nullptr;
            addrs->u1.Function = (ULONG_PTR)hook;
            VirtualProtect(&addrs->u1.Function, sizeof(void*), old, &old);
            return orig;
        }
    }
    return nullptr;
}

// --- 1. "File not found" pop-ups. The Salvation Project build references a few images and movies
// that aren't shipped (mn_tt_menu07, mn_tt_war01, mn_tt_rpa_sz02.omv, ...). The game carries on
// fine without them, but shows a warning box for each one at start-up.
static int (WINAPI* o_MessageBoxW)(HWND, LPCWSTR, LPCWSTR, UINT);
static int g_hiddenBoxes;
static int WINAPI Hook_MessageBoxW(HWND h, LPCWSTR text, LPCWSTR cap, UINT flags) {
    // "...ファイル <name> が見つかりませんでした。" = "...file <name> was not found."
    if (g_cfg.hideMissing && text && (flags & 0xF) == MB_OK && wcsstr(text, L"\x30D5\x30A1\x30A4\x30EB") &&
        wcsstr(text, L"\x304C\x898B\x3064\x304B\x308A\x307E\x305B\x3093\x3067\x3057\x305F")) {
        char u[512];
        WideCharToMultiByte(CP_UTF8, 0, text, -1, u, sizeof u, nullptr, nullptr);
        for (char* c = u; *c; c++) if (*c == '\r' || *c == '\n') *c = ' ';
        g_hiddenBoxes++;
        Log("Hid missing-file message: %s", u);
        return IDOK;
    }
    return o_MessageBoxW(h, text, cap, flags);
}

// --- 2. Intro fast-forward: the game's clocks run IntroSpeed times faster from launch until the
// first click/key press (or 25 s), so the logos and the disclaimer fly by.
static CRITICAL_SECTION g_timeCs;
static double g_warp = 1.0;
static LONGLONG g_qpcFreq = 1, g_realBase = 0, g_virtBase = 0, g_lastVirt = 0;
static bool g_warpUsed = false;
static volatile bool g_introWarp = false;
static DWORD g_introStart;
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
    g_virtBase = v;
    g_realBase = r.QuadPart;
    g_warp = f;
    g_warpUsed = true;
    LeaveCriticalSection(&g_timeCs);
}
static LONGLONG OffsetMs() {
    if (!g_warpUsed) return 0;
    LONGLONG real;
    LONGLONG v = VirtQpc(&real);
    return (v - real) * 1000 / g_qpcFreq;
}
static BOOL WINAPI Hook_QueryPerformanceCounter(LARGE_INTEGER* p) { p->QuadPart = VirtQpc(); return TRUE; }
static DWORD WINAPI Hook_GetTickCount() { return GetTickCount() + (DWORD)OffsetMs(); }
static DWORD WINAPI Hook_timeGetTime() { return timeGetTime() + (DWORD)OffsetMs(); }
static void StopIntroWarp(const char* why) {
    if (!g_introWarp) return;
    g_introWarp = false;
    SetWarp(1.0);
    Log("Intro fast-forward off after %.1f s (%s)", (GetTickCount() - g_introStart) / 1000.0, why);
}
// The title screen's character art (488x512 and 408x512 images) is preloaded at start-up; the first
// time one of them is drawn, the title is on screen and the fast-forward ends.
static std::vector<void*> g_titleArt;
static void IntroTick() {
    if (g_introWarp && GetTickCount() - g_introStart > 12000) StopIntroWarp("time limit");
}

// --- 3. Native-resolution text.
// Siglus draws every character as its own small texture. One engine function makes it:
//   char __thiscall MakeGlyph(TexObj* self, DWORD ch, int size, DWORD color, int mode, int flag, HDC dc)
// (0x6F4EF0). It calls GetGlyphOutlineW(GGO_GRAY8_BITMAP) on dc (font already selected), creates a
// square (size + 0..3) A8R8G8B8 texture through the game's d3d device and fills it. self[0] is the
// IDirect3DTexture9*. We call the same function a second time with size*k and the same font k times
// larger on our own DC, which gives the identical character at k times the resolution, in exactly
// the engine's colours and layout. That texture is bound instead of the 1x one when drawing.
struct HiresGlyph {
    IDirect3DTexture9* tex = nullptr;
    UINT w = 0, h = 0;
    bool ready = false;
};
static int g_textK = 0;                 // text scale for the current device (0 = off)
static bool g_inHiresGlyph = false;     // our own k-times call is running (don't track its texture)
static bool g_diagText;
static float g_uiTextEdge = 0.2f;   // half-width of the UI text edge S-curve (smaller = crisper)
static int g_glyphsRendered, g_glyphLinks, g_glyphFails;
static std::unordered_map<std::string, std::shared_ptr<HiresGlyph>> g_glyphByKey;

typedef char(__attribute__((thiscall)) * PFN_MakeGlyph)(void*, DWORD, int, DWORD, int, int, HDC);
static PFN_MakeGlyph o_MakeGlyph;

// out(x, y) = per-channel max of in(x - dx, y - dy) for dx, dy in [0, box), into a new W x W texture.
static IDirect3DDevice9* g_realDev;
static IDirect3DTexture9* ThickenGlyph(IDirect3DTexture9* src, UINT W, int box) {
    D3DSURFACE_DESC d;
    src->GetLevelDesc(0, &d);
    D3DLOCKED_RECT ls;
    if (!g_realDev || FAILED(src->LockRect(0, &ls, nullptr, D3DLOCK_READONLY))) return nullptr;
    std::vector<DWORD> in((size_t)W * W, 0), tmp((size_t)W * W, 0);
    for (UINT y = 0; y < min(d.Height, W); y++)
        memcpy(&in[(size_t)y * W], (BYTE*)ls.pBits + (size_t)y * ls.Pitch, (size_t)min(d.Width, W) * 4);
    o_TexUnlock(src, 0);
    auto mx = [](DWORD a, DWORD b) {
        DWORD r = 0;
        for (int sh = 0; sh < 32; sh += 8) r |= max((a >> sh) & 0xFF, (b >> sh) & 0xFF) << sh;
        return r;
    };
    for (UINT y = 0; y < W; y++)
        for (UINT x = 0; x < W; x++) {
            DWORD v = 0;
            for (int dx = 0; dx < box && dx <= (int)x; dx++) v = mx(v, in[(size_t)y * W + x - dx]);
            tmp[(size_t)y * W + x] = v;
        }
    IDirect3DTexture9* out = nullptr;
    if (FAILED(g_realDev->CreateTexture(W, W, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &out, nullptr)) || !out) return nullptr;
    D3DLOCKED_RECT lo;
    if (FAILED(out->LockRect(0, &lo, nullptr, 0))) { out->Release(); return nullptr; }
    for (UINT y = 0; y < W; y++) {
        DWORD* row = (DWORD*)((BYTE*)lo.pBits + (size_t)y * lo.Pitch);
        for (UINT x = 0; x < W; x++) {
            DWORD v = 0;
            for (int dy = 0; dy < box && dy <= (int)y; dy++) v = mx(v, tmp[(size_t)(y - dy) * W + x]);
            row[x] = v;
        }
    }
    o_TexUnlock(out, 0);
    return out;
}

static std::shared_ptr<HiresGlyph> GetHiresGlyph(DWORD ch, int size, DWORD color, int mode, int flag, HDC dc, int k) {
    LOGFONTW lf = {};
    if (!GetObjectW(GetCurrentObject(dc, OBJ_FONT), sizeof lf, &lf)) return nullptr;
    char key[256];
    char face[LF_FACESIZE * 3];
    WideCharToMultiByte(CP_UTF8, 0, lf.lfFaceName, -1, face, sizeof face, nullptr, nullptr);
    snprintf(key, sizeof key, "%s|%ld|%ld|%ld|%d|%d|%lu|%d|%08lx|%d|%d|%d", face, lf.lfHeight, lf.lfWidth, lf.lfWeight,
             lf.lfItalic, lf.lfCharSet, ch, size, color, mode, flag, k);
    auto it = g_glyphByKey.find(key);
    if (it != g_glyphByKey.end()) return it->second;

    Prof pr(1);
    auto g = std::make_shared<HiresGlyph>();
    LOGFONTW big = lf;
    big.lfHeight *= k;
    big.lfWidth *= k;
    HDC mdc = CreateCompatibleDC(dc);
    HFONT font = CreateFontIndirectW(&big);
    HGDIOBJ oldF = SelectObject(mdc, font);
    alignas(8) BYTE obj[0x40] = {};     // engine TexObj (0x28 bytes); its constructor only zeroes it
    // Modes 1-3 thicken the glyph (outline/shadow copies) with an (m+1)x(m+1) max filter: a fixed
    // pixel count. So render the plain glyph at k times and thicken it k times as much ourselves.
    int thick = (mode >= 1 && mode <= 3) ? mode : 0;
    g_inHiresGlyph = true;
    char ok = o_MakeGlyph(obj, ch, size * k, color, thick ? 0 : mode, flag, mdc);
    g_inHiresGlyph = false;
    SelectObject(mdc, oldF);
    DeleteObject(font);
    DeleteDC(mdc);
    IDirect3DTexture9* t = *(IDirect3DTexture9**)obj;   // we keep the engine's reference
    if (ok && t && thick) {
        IDirect3DTexture9* th = ThickenGlyph(t, (size + thick) * k, k * (thick + 1));
        t->Release();
        t = th;
        ok = t != nullptr;
    }
    if (ok && t) {
        D3DSURFACE_DESC d;
        t->GetLevelDesc(0, &d);
        g->tex = t;
        g->w = d.Width;
        g->h = d.Height;
        g->ready = true;
        g_glyphsRendered++;
    } else {
        if (t) t->Release();
        g_glyphFails++;
        if (g_glyphFails <= 5) Log("Hi-res glyph failed: ch %lu size %d mode %d", ch, size, mode);
    }
    g_glyphByKey[key] = g;
    return g;
}

static char __attribute__((thiscall)) Hook_MakeGlyph(void* self, DWORD ch, int size, DWORD color, int mode, int flag, HDC dc) {
    char r = o_MakeGlyph(self, ch, size, color, mode, flag, dc);
    if (!r || g_textK < 2 || g_inHiresGlyph || !dc) return r;
    IDirect3DTexture9* t = *(IDirect3DTexture9**)self;
    if (!t) return r;
    auto g = GetHiresGlyph(ch, size, color, mode, flag, dc, g_textK);
    if (!g || !g->ready) return r;
    Lock l;
    auto it = g_res.find(t);
    if (it != g_res.end() && it->second.kind == RK_ART) {
        it->second.glyph = g;
        it->second.dirty = true;
        g_glyphLinks++;
        if (g_glyphLinks <= 3 || g_diagText)
            Log("Glyph %lu size %d mode %d flag %d color %08lx: 1x %ux%u -> hi-res %ux%u", ch, size, mode, flag, color,
                it->second.w, it->second.h, g->w, g->h);
    }
    return r;
}

static void InstallSiglusHooks() {
    HMODULE exe = GetModuleHandleA(nullptr);
    o_MessageBoxW = (decltype(o_MessageBoxW))PatchIat(exe, "USER32.dll", "MessageBoxW", (void*)Hook_MessageBoxW);
    Log("Missing-file pop-up filter %s", o_MessageBoxW ? "installed" : "NOT installed");

    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_qpcFreq = f.QuadPart;
    if (g_cfg.introSpeed > 1) {
        bool a = PatchIat(exe, "KERNEL32.dll", "QueryPerformanceCounter", (void*)Hook_QueryPerformanceCounter) != nullptr;
        bool b = PatchIat(exe, "KERNEL32.dll", "GetTickCount", (void*)Hook_GetTickCount) != nullptr;
        bool c = PatchIat(exe, "WINMM.dll", "timeGetTime", (void*)Hook_timeGetTime) != nullptr;
        if (a || b || c) {
            g_introStart = GetTickCount();
            SetWarp(g_cfg.introSpeed);
            g_introWarp = true;
            Log("Intro fast-forward x%d (clocks: qpc %d, tick %d, tgt %d)", g_cfg.introSpeed, a, b, c);
        }
    }

    // push ebp; mov ebp,esp; push -1; push <SEH handler> (the handler address is relocated by ASLR)
    static const BYTE kGlyphPrologue[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
    BYTE* g = ExeVA(0x6F4EF0);
    if (!IsBadReadPtr(g, 10) && memcmp(g, kGlyphPrologue, sizeof kGlyphPrologue) == 0 && g[5] == 0x68 &&
        *(DWORD*)(g + 6) == 0x9CE7E8 - 0x400000 + (DWORD)GetModuleHandleA(nullptr))
        o_MakeGlyph = (PFN_MakeGlyph)InlineHook(g, 5, kGlyphPrologue, (void*)Hook_MakeGlyph);
    Log("Glyph hook %s", o_MakeGlyph ? "installed" : "NOT installed (unknown game build: text will be upscaled instead)");
}

// ------------------------------------------------------------------ frame rate cap
// Waits until the next frame is due: a high-resolution timer sleeps for most of the gap (no CPU
// use), then a short spin hits the exact moment so frame pacing stays even.
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
static void LimitFrameRate() {
    static LARGE_INTEGER freq, last;
    static HANDLE timer;
    if (g_cfg.fpsLimit <= 0) { last.QuadPart = 0; return; }
    if (!freq.QuadPart) {
        QueryPerformanceFrequency(&freq);
        timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) {   // older Windows: ordinary timer with 1 ms scheduler resolution
            timeBeginPeriod(1);
            timer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
        }
    }
    LONGLONG period = freq.QuadPart / g_cfg.fpsLimit;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    LONGLONG due = last.QuadPart + period;
    if (!last.QuadPart || now.QuadPart >= due) {   // first frame, or already late: don't try to catch up
        last = now;
        return;
    }
    LONGLONG spin = freq.QuadPart / 2000;   // last 0.5 ms
    LONGLONG wait = due - now.QuadPart - spin;
    if (wait > 0 && timer) {
        LARGE_INTEGER t;
        t.QuadPart = -(wait * 10000000 / freq.QuadPart);   // relative, 100 ns units
        if (SetWaitableTimer(timer, &t, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 100);
    }
    do { YieldProcessor(); QueryPerformanceCounter(&now); } while (now.QuadPart < due);
    last.QuadPart = due;
}

// ------------------------------------------------------------------ screenshots
// The frame is shrunk on the GPU and read back once; PNG encoding and the clipboard copy run on
// a background thread so the game never waits for them.
struct ShotJob { std::vector<DWORD> px; UINT w, h; wchar_t path[MAX_PATH]; bool clip; };

static bool SavePng(const ShotJob& j) {
    IWICImagingFactory* f = nullptr;
    IWICStream* st = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, (void**)&f)) &&
        SUCCEEDED(f->CreateStream(&st)) && SUCCEEDED(st->InitializeFromFilename(j.path, GENERIC_WRITE)) &&
        SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
        SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) &&
        SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(j.w, j.h))) {
        // PNG takes 24-bit BGR directly (it would silently switch a 32-bit format to this anyway).
        WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
        UINT stride = (j.w * 3 + 3) & ~3u;
        std::vector<BYTE> rgb((size_t)stride * j.h);
        for (UINT y = 0; y < j.h; y++) {
            BYTE* d = &rgb[(size_t)y * stride];
            const DWORD* s = &j.px[(size_t)y * j.w];
            for (UINT x = 0; x < j.w; x++) { d[x * 3] = (BYTE)s[x]; d[x * 3 + 1] = (BYTE)(s[x] >> 8); d[x * 3 + 2] = (BYTE)(s[x] >> 16); }
        }
        ok = SUCCEEDED(fr->SetPixelFormat(&fmt)) && IsEqualGUID(fmt, GUID_WICPixelFormat24bppBGR) &&
             SUCCEEDED(fr->WritePixels(j.h, stride, (UINT)rgb.size(), rgb.data())) &&
             SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
    }
    if (fr) fr->Release();
    if (enc) enc->Release();
    if (st) st->Release();
    if (f) f->Release();
    return ok;
}

static void CopyToClipboard(const ShotJob& j) {
    size_t bytes = (size_t)j.w * j.h * 4;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + bytes);
    if (!mem) return;
    BYTE* p = (BYTE*)GlobalLock(mem);
    BITMAPINFOHEADER bh = {};
    bh.biSize = sizeof(bh);
    bh.biWidth = j.w;
    bh.biHeight = j.h;   // bottom-up, the most compatible layout for pasting
    bh.biPlanes = 1;
    bh.biBitCount = 32;
    bh.biCompression = BI_RGB;
    memcpy(p, &bh, sizeof(bh));
    DWORD* d = (DWORD*)(p + sizeof(bh));
    for (UINT y = 0; y < j.h; y++)
        for (UINT x = 0; x < j.w; x++) d[(size_t)(j.h - 1 - y) * j.w + x] = j.px[(size_t)y * j.w + x] | 0xFF000000;
    GlobalUnlock(mem);
    for (int tries = 0; tries < 10; tries++) {
        if (OpenClipboard(nullptr)) {
            EmptyClipboard();
            if (!SetClipboardData(CF_DIB, mem)) GlobalFree(mem);
            CloseClipboard();
            return;
        }
        Sleep(20);
    }
    GlobalFree(mem);
}

static DWORD WINAPI ShotThread(LPVOID arg) {
    std::unique_ptr<ShotJob> j((ShotJob*)arg);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool ok = SavePng(*j);
    if (j->clip) CopyToClipboard(*j);
    CoUninitialize();
    char path[MAX_PATH * 2];
    WideCharToMultiByte(CP_UTF8, 0, j->path, -1, path, sizeof(path), nullptr, nullptr);
    Log("Screenshot %ux%u %s: %s", j->w, j->h, ok ? "saved" : "FAILED to save", path);
    return 0;
}

// Folder for screenshots: ScreenshotFolder from the ini, or Pictures\Rewrite+. Returns false on failure.
static bool ScreenshotFolder(wchar_t* out) {
    if (g_cfg.shotFolder[0]) {
        MultiByteToWideChar(CP_ACP, 0, g_cfg.shotFolder, -1, out, MAX_PATH);
    } else {
        PWSTR pics = nullptr;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pics))) return false;
        _snwprintf(out, MAX_PATH, L"%s\\Rewrite+", pics);
        CoTaskMemFree(pics);
    }
    int r = SHCreateDirectoryExW(nullptr, out, nullptr);
    return r == ERROR_SUCCESS || r == ERROR_ALREADY_EXISTS || r == ERROR_FILE_EXISTS;
}

// ------------------------------------------------------------------ device wrapper
struct GameVertex { float x, y, z, rhw; DWORD color; float u, v; };   // FVF 0x144
struct UpVertex { float x, y, z, w; DWORD color; float u, v; };

class UpscaleD3D;

class UpscaleDevice : public Direct3DDevice9Base {
public:
    ULONG refs = 1;
    IDirect3D9* parent;
    HWND hwnd;

    // Tracked state (raw pointers, used only for identity comparisons).
    IDirect3DSurface9* backBuffer = nullptr;
    IDirect3DSurface9* curRT0 = nullptr;
    IDirect3DBaseTexture9* curTex0 = nullptr;     // == gameTex[0]
    DWORD curFVF = 0;

    // Hi-res pipeline state.
    float S = 1.0f;                                // internal render scale
    bool hires = false;
    bool rtScaled = false;                         // current render target 0 is an enlarged one
    DWORD zEnable = D3DZB_TRUE;
    static const int kStages = 8;
    IDirect3DBaseTexture9* gameTex[kStages] = {};  // what the game thinks is bound
    IDirect3DBaseTexture9* boundTex[kStages] = {}; // what is really bound (may be a shadow)
    D3DVIEWPORT9 gameVP = {};
    RECT gameScissor = {};
    bool haveScissor = false;
    DWORD frameNo = 0;
    IDirect3DPixelShader9* psArtCache[M_COUNT][2] = {};   // RGBA art upscalers per mode (+ sharpening)
    IDirect3DPixelShader9* psUiText = nullptr;            // crisp-edge filter for labels/buttons
    bool psUiTextFailed = false;
    bool psArtFailed[M_COUNT][2] = {};
    int shadowsBuilt = 0;
    bool warnedRhwVB = false, warnedUpdate = false;

    // Our resources.
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps[M_COUNT] = {};
    IDirect3DPixelShader9* psRcas = nullptr;
    IDirect3DPixelShader9* psOsd = nullptr;
    bool psFailed[M_COUNT] = {};
    IDirect3DVertexDeclaration9* decl = nullptr;
    IDirect3DStateBlock9* saved = nullptr;
    IDirect3DTexture9* temp = nullptr;      // full-res intermediate for the sharpening pass
    UINT tempW = 0, tempH = 0;
    IDirect3DTexture9* osdTex = nullptr;
    UINT osdW = 0, osdH = 0;
    DWORD osdUntil = 0;
    bool compare = false;                    // F11 A/B: temporarily show the game's own scaling
    bool initFailed = false;
    int replacedFrames = 0;
    bool loggedSkip = false;

    UpscaleDevice(IDirect3DDevice9* r, IDirect3D9* p, HWND w, float scale) : Direct3DDevice9Base(r), parent(p), hwnd(w) {
        RefreshBackBuffer();
        curRT0 = backBuffer;
        HookWindow(w);
        g_realDev = m_real;
        SetScale(scale);
        if (g_cfg.osd) ShowOsd();
    }

    // The scale follows the back buffer: Siglus creates the device at 1280x720 and then Resets it to
    // the window / fullscreen size, re-creating its render targets afterwards.
    void SetScale(float scale) {
        S = scale;
        bool was = hires;
        hires = S > 1.05f;
        if (hires && !was) InstallTextureHooks(m_real);
        g_textK = 0;
        // Whole-number scales render glyphs at exactly S; fractional ones (1920x1080 window = 1.5) render at
        // the next whole multiple and are area-downsampled into the copy.
        if (hires && g_cfg.nativeText && o_MakeGlyph && S >= 1.2f)
            g_textK = fabsf(S - roundf(S)) < 0.01f ? (int)roundf(S) : (int)ceilf(S);
        Log("Internal render scale %.3f (%s), native text %s (glyphs at %dx)", S, hires ? "hi-res pipeline ON" : "off",
            g_textK ? "on" : "off", g_textK);
    }
    static float ScaleFor(UINT bw, UINT bh) {
        float scale = 1.0f;
        if (g_cfg.renderScale && g_cfg.baseW > 0 && g_cfg.baseH > 0)
            scale = min((float)bw / g_cfg.baseW, (float)bh / g_cfg.baseH);
        if (scale > 4.0f) scale = 4.0f;
        if (scale < 1.0f) scale = 1.0f;
        return scale;
    }

    // ---- hi-res helpers
    static UINT NextPow2(UINT v) { UINT p = 1; while (p < v) p <<= 1; return p; }
    bool IsScreenSize(UINT w, UINT h) const {
        UINT bw = g_cfg.baseW, bh = g_cfg.baseH;
        return (w == bw && h == bh) || (w == NextPow2(bw) && h == NextPow2(bh));
    }
    UINT Sc(UINT v) const { return (UINT)ceilf(v * S - 0.001f); }
    LONG ScL(LONG v) const { return (LONG)floorf(v * S + 0.5f); }

    bool IsScaledSurface(IDirect3DSurface9* s) {
        if (!hires || !s) return false;
        {
            Lock l;
            auto it = g_res.find(s);
            if (it != g_res.end()) return it->second.kind == RK_SCALED_SURF;
        }
        IDirect3DTexture9* c = nullptr;
        bool scaled = false;
        if (SUCCEEDED(s->GetContainer(IID_IDirect3DTexture9, (void**)&c)) && c) {
            Lock l;
            auto it = g_res.find(c);
            scaled = it != g_res.end() && it->second.kind == RK_SCALED_TEX;
            c->Release();
        }
        return scaled;
    }
    bool IsScaledTexture(IDirect3DBaseTexture9* t) {
        if (!hires || !t) return false;
        Lock l;
        auto it = g_res.find(t);
        return it != g_res.end() && it->second.kind == RK_SCALED_TEX;
    }
    RECT ScaleRect(const RECT& r) const { return {ScL(r.left), ScL(r.top), ScL(r.right), ScL(r.bottom)}; }

    void ApplyViewportAndScissor() {
        if (gameVP.Width) {
            D3DVIEWPORT9 v = gameVP;
            if (rtScaled) { v.X = ScL(v.X); v.Y = ScL(v.Y); v.Width = Sc(v.Width); v.Height = Sc(v.Height); }
            m_real->SetViewport(&v);
        }
        if (haveScissor) {
            RECT r = rtScaled ? ScaleRect(gameScissor) : gameScissor;
            m_real->SetScissorRect(&r);
        }
    }

    ~UpscaleDevice() {
        ReleaseDefaultPool();
        if (vs) vs->Release();
        for (auto* p : ps) if (p) p->Release();
        if (psRcas) psRcas->Release();
        if (psOsd) psOsd->Release();
        if (decl) decl->Release();
        if (osdTex) osdTex->Release();
    }

    void ReleaseDefaultPool() {
        if (saved) { saved->Release(); saved = nullptr; }
        if (temp) { temp->Release(); temp = nullptr; tempW = tempH = 0; }
        ReleaseAllShadows();
    }

    void ReleaseAllShadows() {
        {
            Lock l;
            for (auto& kv : g_res)
                if (kv.second.shadow) {
                    g_pendingRelease.push_back(kv.second.shadow);
                    kv.second.shadow = nullptr;
                    kv.second.bytes = 0;
                    kv.second.dirty = true;
                }
            g_shadowBytes = 0;
        }
        HousekeepShadows();
    }

    void RefreshBackBuffer() {
        backBuffer = nullptr;
        IDirect3DSurface9* bb = nullptr;
        if (SUCCEEDED(m_real->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
            backBuffer = bb;
            bb->Release();   // swap chain keeps it alive
        }
    }

    // ---- IUnknown
    ULONG STDMETHODCALLTYPE AddRef() override { ++refs; return m_real->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override {
        if (refs == 1) {
            // Free our own objects first so the real device can actually be destroyed.
            ReleaseDefaultPool();
            if (vs) { vs->Release(); vs = nullptr; }
            for (auto*& p : ps) if (p) { p->Release(); p = nullptr; }
            if (psRcas) { psRcas->Release(); psRcas = nullptr; }
            if (psOsd) { psOsd->Release(); psOsd = nullptr; }
            if (decl) { decl->Release(); decl = nullptr; }
            if (osdTex) { osdTex->Release(); osdTex = nullptr; }
            for (auto& row : psArtCache) for (auto*& p : row) if (p) { p->Release(); p = nullptr; }
            if (psUiText) { psUiText->Release(); psUiText = nullptr; }
            ReleaseRhwVariants();
        }
        ULONG r = m_real->Release();
        if (--refs == 0) { Log("Device released"); delete this; }
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDirect3DDevice9) { AddRef(); *ppv = this; return S_OK; }
        return m_real->QueryInterface(riid, ppv);
    }
    HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D9** pp) override { parent->AddRef(); *pp = parent; return S_OK; }

    // ---- state tracking
    HRESULT STDMETHODCALLTYPE SetRenderTarget(DWORD i, IDirect3DSurface9* s) override {
        HRESULT hr = m_real->SetRenderTarget(i, s);
        if (i == 0 && SUCCEEDED(hr)) {
            curRT0 = s;
            rtScaled = IsScaledSurface(s);
            // D3D resets the viewport to the whole target; remember it in game units.
            D3DSURFACE_DESC d;
            if (s && SUCCEEDED(s->GetDesc(&d))) {
                UINT w = d.Width, h = d.Height;
                if (rtScaled) { w = (UINT)floorf(w / S + 0.5f); h = (UINT)floorf(h / S + 0.5f); }
                gameVP = {0, 0, w, h, 0.0f, 1.0f};
            }
            if (haveScissor) {
                RECT r = rtScaled ? ScaleRect(gameScissor) : gameScissor;
                m_real->SetScissorRect(&r);
            }
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE SetTexture(DWORD stage, IDirect3DBaseTexture9* t) override {
        if (g_introWarp && t && std::find(g_titleArt.begin(), g_titleArt.end(), (void*)t) != g_titleArt.end()) {
            StopIntroWarp("title screen");
            g_titleArt.clear();
        }
        if (stage == 0) curTex0 = t;
        if (stage < (DWORD)kStages) { gameTex[stage] = t; boundTex[stage] = t; }
        return m_real->SetTexture(stage, t);
    }
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD stage, IDirect3DBaseTexture9** t) override {
        if (stage < (DWORD)kStages && t) {
            *t = gameTex[stage];
            if (*t) (*t)->AddRef();
            return D3D_OK;
        }
        return m_real->GetTexture(stage, t);
    }
    HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE st, DWORD v) override {
        if (st == D3DRS_ZENABLE) zEnable = v;
        return m_real->SetRenderState(st, v);
    }
    HRESULT STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT9* v) override {
        if (!v) return m_real->SetViewport(v);
        gameVP = *v;
        if (!rtScaled) return m_real->SetViewport(v);
        D3DVIEWPORT9 s = *v;
        s.X = ScL(v->X); s.Y = ScL(v->Y); s.Width = Sc(v->Width); s.Height = Sc(v->Height);
        return m_real->SetViewport(&s);
    }
    HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9* v) override {
        if (v && gameVP.Width) { *v = gameVP; return D3D_OK; }
        return m_real->GetViewport(v);
    }
    HRESULT STDMETHODCALLTYPE SetScissorRect(const RECT* r) override {
        if (!r) return m_real->SetScissorRect(r);
        gameScissor = *r;
        haveScissor = true;
        if (!rtScaled) return m_real->SetScissorRect(r);
        RECT s = ScaleRect(*r);
        return m_real->SetScissorRect(&s);
    }
    HRESULT STDMETHODCALLTYPE Clear(DWORD n, const D3DRECT* r, DWORD fl, D3DCOLOR c, float z, DWORD st) override {
        if (!rtScaled || !n || !r) return m_real->Clear(n, r, fl, c, z, st);
        std::vector<D3DRECT> sr(r, r + n);
        for (auto& x : sr) { x.x1 = ScL(x.x1); x.y1 = ScL(x.y1); x.x2 = ScL(x.x2); x.y2 = ScL(x.y2); }
        return m_real->Clear(n, sr.data(), fl, c, z, st);
    }

    // ---- resource creation: enlarge the screen-sized targets, register 2D art
    HRESULT STDMETHODCALLTYPE CreateTexture(UINT w, UINT h, UINT lv, DWORD u, D3DFORMAT f, D3DPOOL p,
                                            IDirect3DTexture9** t, HANDLE* sh) override {
        bool titleArt = g_introWarp && h == 512 && (w == 488 || w == 408);
        if (hires && (u & D3DUSAGE_RENDERTARGET) && IsScreenSize(w, h)) {
            HRESULT hr = m_real->CreateTexture(Sc(w), Sc(h), lv, u, f, p, t, sh);
            if (SUCCEEDED(hr) && *t) {
                ResInfo ri; ri.kind = RK_SCALED_TEX; ri.w = w; ri.h = h;
                TrackResource(*t, ri);
                HookDescFor(*t, true);
                Log("Render target %ux%u -> %ux%u", w, h, Sc(w), Sc(h));
                return hr;
            }
            Log("WARNING: could not enlarge render target %ux%u (0x%08lx), using original size", w, h, hr);
        }
        HRESULT hr = m_real->CreateTexture(w, h, lv, u, f, p, t, sh);
        if (u & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL))
            Log("Other %s texture %ux%u fmt %d levels %u", (u & D3DUSAGE_DEPTHSTENCIL) ? "depth" : "target", w, h, (int)f, lv);
        if (hires && SUCCEEDED(hr) && *t && p == D3DPOOL_MANAGED && !(u & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) &&
            lv <= 1 && !g_inHiresGlyph && (f == D3DFMT_A8R8G8B8 || f == D3DFMT_X8R8G8B8)) {
            ResInfo ri; ri.kind = RK_ART; ri.w = w; ri.h = h;
            TrackResource(*t, ri);
        }
        if (titleArt && SUCCEEDED(hr) && *t) g_titleArt.push_back(*t);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, DWORD q,
                                                        WINBOOL d, IDirect3DSurface9** s, HANDLE* sh) override {
        if (hires && IsScreenSize(w, h)) {
            HRESULT hr = m_real->CreateDepthStencilSurface(Sc(w), Sc(h), f, ms, q, d, s, sh);
            if (SUCCEEDED(hr) && *s) {
                ResInfo ri; ri.kind = RK_SCALED_SURF; ri.w = w; ri.h = h;
                TrackResource(*s, ri);
                HookDescFor(*s, false);
                Log("Depth buffer %ux%u -> %ux%u (ms=%d)", w, h, Sc(w), Sc(h), ms);
                return hr;
            }
        }
        Log("Other depth surface %ux%u fmt %d ms %d", w, h, (int)f, (int)ms);
        return m_real->CreateDepthStencilSurface(w, h, f, ms, q, d, s, sh);
    }
    HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, DWORD q,
                                                 WINBOOL lk, IDirect3DSurface9** s, HANDLE* sh) override {
        if (hires && IsScreenSize(w, h)) {
            HRESULT hr = m_real->CreateRenderTarget(Sc(w), Sc(h), f, ms, q, lk, s, sh);
            if (SUCCEEDED(hr) && *s) {
                ResInfo ri; ri.kind = RK_SCALED_SURF; ri.w = w; ri.h = h;
                TrackResource(*s, ri);
                HookDescFor(*s, false);
                Log("Render surface %ux%u -> %ux%u (ms=%d)", w, h, Sc(w), Sc(h), ms);
                return hr;
            }
        }
        Log("Other render surface %ux%u fmt %d ms %d", w, h, (int)f, (int)ms);
        return m_real->CreateRenderTarget(w, h, f, ms, q, lk, s, sh);
    }

    // Anisotropic filtering: the battle camera looks at the ground at a steep angle, where plain
    // trilinear filtering smears the textures. For flat 2D quads it makes no difference.
    HRESULT STDMETHODCALLTYPE SetSamplerState(DWORD st, D3DSAMPLERSTATETYPE t, DWORD v) override {
        if (g_cfg.aniso > 1) {
            if (t == D3DSAMP_MINFILTER && v == D3DTEXF_LINEAR) {
                m_real->SetSamplerState(st, D3DSAMP_MAXANISOTROPY, (DWORD)g_cfg.aniso);
                v = D3DTEXF_ANISOTROPIC;
            } else if (t == D3DSAMP_MAXANISOTROPY) {
                return S_OK;
            }
        }
        return m_real->SetSamplerState(st, t, v);
    }

    // ---- copies between surfaces
    HRESULT STDMETHODCALLTYPE StretchRect(IDirect3DSurface9* a, const RECT* ra, IDirect3DSurface9* b, const RECT* rb,
                                          D3DTEXTUREFILTERTYPE f) override {
        if (!hires) return m_real->StretchRect(a, ra, b, rb, f);
        RECT sa, sb;
        if (ra && IsScaledSurface(a)) { sa = ScaleRect(*ra); ra = &sa; }
        if (rb && IsScaledSurface(b)) { sb = ScaleRect(*rb); rb = &sb; }
        return m_real->StretchRect(a, ra, b, rb, f);
    }
    HRESULT STDMETHODCALLTYPE ColorFill(IDirect3DSurface9* s, const RECT* r, D3DCOLOR c) override {
        RECT sr;
        if (r && IsScaledSurface(s)) { sr = ScaleRect(*r); r = &sr; }
        return m_real->ColorFill(s, r, c);
    }
    HRESULT STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9* src, IDirect3DSurface9* dst) override {
        if (!IsScaledSurface(src)) return m_real->GetRenderTargetData(src, dst);
        // Read-back of an enlarged target (e.g. save thumbnails): shrink it to the size the game expects.
        D3DSURFACE_DESC dd;
        dst->GetDesc(&dd);
        IDirect3DSurface9* tmp = nullptr;
        HRESULT hr = m_real->CreateRenderTarget(dd.Width, dd.Height, dd.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &tmp, nullptr);
        if (FAILED(hr)) return hr;
        hr = m_real->StretchRect(src, nullptr, tmp, nullptr, D3DTEXF_LINEAR);
        if (SUCCEEDED(hr)) hr = m_real->GetRenderTargetData(tmp, dst);
        tmp->Release();
        Log("Read-back of hi-res target shrunk to %ux%u -> 0x%08lx", dd.Width, dd.Height, hr);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9* a, const RECT* r, IDirect3DSurface9* b, const POINT* pt) override {
        if (!warnedUpdate && IsScaledSurface(b)) { warnedUpdate = true; Log("WARNING: UpdateSurface into a hi-res target"); }
        return m_real->UpdateSurface(a, r, b, pt);
    }
    HRESULT STDMETHODCALLTYPE SetFVF(DWORD fvf) override { curFVF = fvf; return m_real->SetFVF(fvf); }
    HRESULT STDMETHODCALLTYPE SetVertexDeclaration(IDirect3DVertexDeclaration9* d) override {
        curFVF = 0;
        return m_real->SetVertexDeclaration(d);
    }

    HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* pp) override {
        ReleaseDefaultPool();
        HRESULT hr = m_real->Reset(pp);
        Log("Reset %ux%u windowed=%d -> 0x%08lx", pp ? pp->BackBufferWidth : 0, pp ? pp->BackBufferHeight : 0, pp ? pp->Windowed : -1, hr);
        RefreshBackBuffer();
        if (SUCCEEDED(hr) && backBuffer) {
            D3DSURFACE_DESC bd;
            backBuffer->GetDesc(&bd);
            SetScale(ScaleFor(bd.Width, bd.Height));
        }
        curRT0 = backBuffer;
        curTex0 = nullptr;
        curFVF = 0;
        rtScaled = false;
        haveScissor = false;
        gameVP = {};
        for (int i = 0; i < kStages; i++) gameTex[i] = boundTex[i] = nullptr;
        return hr;
    }

    // ---- the final-composite draw
    bool IsFinalComposite(D3DPRIMITIVETYPE type, UINT count) {
        if (type != D3DPT_TRIANGLESTRIP || count != 2) return false;
        if (!backBuffer || curRT0 != backBuffer) return false;
        if (curFVF != (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1)) return false;
        if (!curTex0 || curTex0->GetType() != D3DRTYPE_TEXTURE) return false;
        D3DSURFACE_DESC d;
        if (FAILED(((IDirect3DTexture9*)curTex0)->GetLevelDesc(0, &d))) return false;
        if (!(d.Usage & D3DUSAGE_RENDERTARGET)) return false;
        return true;
    }

    HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE type, UINT start, UINT count) override {
        int mode = compare ? M_GAME : g_cfg.mode;
        if (mode != M_GAME && !initFailed && IsFinalComposite(type, count)) {
            if (DrawUpscaled(mode, start)) return D3D_OK;
        }
        PrepareDraw();
        if (rtScaled && IsRhwDraw() && BeginRhwScale()) {
            HRESULT hr = m_real->DrawPrimitive(type, start, count);
            EndRhwScale();
            return hr;
        }
        return m_real->DrawPrimitive(type, start, count);
    }
    void DiagDrawShader() {
        static std::vector<void*> done;
        if (!curVS || done.size() >= 4 || !IniInt("DiagShaders", 0)) return;
        if (std::find(done.begin(), done.end(), (void*)curVS) != done.end()) return;
        done.push_back(curVS);
        UINT sz = 0;
        curVS->GetFunction(nullptr, &sz);
        std::vector<DWORD> fn(sz / 4 + 1);
        curVS->GetFunction(fn.data(), &sz);
        Log("Draw with fvf 0x%lx rt %s:", curFVF, rtScaled ? "scaled" : "1x");
        DumpShader("drawVS", fn.data(), curVS);
        float c[16 * 4];
        m_real->GetVertexShaderConstantF(0, c, 16);
        for (int i = 0; i < 16; i++) Log("  c%d = %g %g %g %g", i, c[i * 4], c[i * 4 + 1], c[i * 4 + 2], c[i * 4 + 3]);
    }
    // --- one-frame draw trace: create an empty file "rewrite_trace" in the game folder
    int traceFrames = 0;
    std::vector<void*> tracedPS;
    void TraceDraw(const char* what, INT b, UINT mi) {
        if (!traceFrames) return;
        IDirect3DBaseTexture9* t = gameTex[0];
        char ts[96] = "none";
        bool glyph = false;
        if (t && t->GetType() == D3DRTYPE_TEXTURE) {
            D3DSURFACE_DESC d;
            ((IDirect3DTexture9*)t)->GetLevelDesc(0, &d);
            Lock l;
            auto it = g_res.find(t);
            glyph = it != g_res.end() && it->second.glyph;
            sprintf(ts, "%ux%u lv%lu%s%s", d.Width, d.Height, t->GetLevelCount(), glyph ? " GLYPH" : "",
                    (it != g_res.end() && it->second.shadow) ? " +shadow" : "");
        }
        IDirect3DPixelShader9* ps = nullptr;
        m_real->GetPixelShader(&ps);
        if (ps) ps->Release();
        DWORD sb, db, ab, mip, lodb;
        m_real->GetRenderState(D3DRS_SRCBLEND, &sb);
        m_real->GetRenderState(D3DRS_DESTBLEND, &db);
        m_real->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab);
        m_real->GetSamplerState(0, D3DSAMP_MIPFILTER, &mip);
        m_real->GetSamplerState(0, D3DSAMP_MIPMAPLODBIAS, &lodb);
        char vs[160] = "";
        IDirect3DVertexBuffer9* vb = nullptr; UINT off = 0, st = 0;
        if (m_real->GetStreamSource(0, &vb, &off, &st) == D3D_OK && vb) {
            void* p = nullptr;
            UINT at = off + (UINT)(b + (INT)mi) * st;
            if (st >= 28 && SUCCEEDED(vb->Lock(at, st * 2, &p, D3DLOCK_READONLY)) && p) {
                const float* f = (const float*)p;
                sprintf(vs, "v0=(%.1f,%.1f) c=%08lx uv=(%.3f,%.3f) v1=(%.1f,%.1f)", f[0], f[1], ((const DWORD*)p)[4], f[5], f[6], f[st / 4], f[st / 4 + 1]);
                vb->Unlock();
            }
            vb->Release();
        }
        Log("  %s rt%s tex=%s ps=%p blend=%lu %lu/%lu mip=%lu bias=%08lx %s", what, rtScaled ? "S" : "1", ts, ps, ab, sb, db, mip, lodb, vs);
        if (glyph && ps && std::find(tracedPS.begin(), tracedPS.end(), (void*)ps) == tracedPS.end() && tracedPS.size() < 6) {
            tracedPS.push_back(ps);
            UINT sz = 0;
            ps->GetFunction(nullptr, &sz);
            std::vector<DWORD> fn(sz / 4 + 1);
            ps->GetFunction(fn.data(), &sz);
            DumpShader("glyphPS", fn.data(), ps);
            float c[8 * 4];
            m_real->GetPixelShaderConstantF(0, c, 8);
            for (int i = 0; i < 8; i++) Log("    pc%d = %g %g %g %g", i, c[i * 4], c[i * 4 + 1], c[i * 4 + 2], c[i * 4 + 3]);
        }
    }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE t, INT b, UINT mi, UINT nv, UINT si, UINT pc) override {
        TraceDraw("DIP", b, mi);
        DiagDrawShader();
        PrepareDraw();
        if (rtScaled && IsRhwDraw() && BeginRhwScale()) {
            HRESULT hr = m_real->DrawIndexedPrimitive(t, b, mi, nv, si, pc);
            EndRhwScale();
            return hr;
        }
        return m_real->DrawIndexedPrimitive(t, b, mi, nv, si, pc);
    }

    // ---- pre-transformed (pixel-space) draws from vertex buffers into enlarged targets.
    // Such vertices skip the viewport transform, so we route them through a small vs_2_0 shader
    // (compatible with the fixed-function pixel pipeline) that scales the pixel coordinates by S.
    IDirect3DVertexShader9* curVS = nullptr;
    struct RhwVariant { DWORD fvf; IDirect3DVertexDeclaration9* decl; IDirect3DVertexShader9* vs; };
    std::vector<RhwVariant> rhwVariants;
    // --- diagnostics (DiagShaders=1): disassemble the game's shaders and log distinct VS constants
    HRESULT STDMETHODCALLTYPE CreateVertexShader(const DWORD* f, IDirect3DVertexShader9** out) override {
        HRESULT hr = m_real->CreateVertexShader(f, out);
        static int n;
        if (IniInt("DiagShaders", 0) && n++ < 6) DumpShader("VS", f, out ? *out : nullptr);
        return hr;
    }
    void DumpShader(const char* kind, const DWORD* f, void* obj) {
        typedef HRESULT(WINAPI * PFN_Dis)(LPCVOID, SIZE_T, UINT, LPCSTR, ID3DBlob**);
        static PFN_Dis dis;
        if (!dis) { HMODULE m = LoadLibraryA("d3dcompiler_47.dll"); if (m) dis = (PFN_Dis)GetProcAddress(m, "D3DDisassemble"); }
        size_t len = 0;
        while (f[len] != 0x0000FFFF && len < 100000) len++;
        ID3DBlob* b = nullptr;
        if (dis && SUCCEEDED(dis(f, (len + 1) * 4, 0, nullptr, &b)) && b) {
            Log("%s %p:\n%s", kind, obj, (const char*)b->GetBufferPointer());
            b->Release();
        }
    }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantF(UINT r, const float* d, UINT c) override {
        static int n;
        if (n < 60 && IniInt("DiagShaders", 0)) {
            static std::vector<std::string> seen;
            char b[512]; int o = sprintf(b, "VSConst r%u n%u (rt %s):", r, c, rtScaled ? "scaled" : "1x");
            for (UINT i = 0; i < c * 4 && i < 32; i++) o += sprintf(b + o, " %g", d[i]);
            if (std::find(seen.begin(), seen.end(), std::string(b)) == seen.end()) { seen.push_back(b); n++; Log("%s", b); }
        }
        return m_real->SetVertexShaderConstantF(r, d, c);
    }
    HRESULT STDMETHODCALLTYPE SetVertexShader(IDirect3DVertexShader9* s) override {
        curVS = s;
        return m_real->SetVertexShader(s);
    }
    RhwVariant* GetRhwVariant(DWORD fvf) {
        for (auto& v : rhwVariants) if (v.fvf == fvf) return v.vs ? &v : nullptr;
        RhwVariant var = {fvf, nullptr, nullptr};
        std::vector<D3DVERTEXELEMENT9> el;
        std::string in = "struct I { float4 p : POSITION0;", body, outs = "struct O { float4 p : POSITION; float4 d : COLOR0; float4 s : COLOR1;";
        WORD off = 16;
        el.push_back({0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0});
        bool ok = true;
        if (fvf & D3DFVF_NORMAL) ok = false;          // not valid with XYZRHW in practice
        if (fvf & D3DFVF_PSIZE) { el.push_back({0, off, D3DDECLTYPE_FLOAT1, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_PSIZE, 0}); off += 4; }
        if (fvf & D3DFVF_DIFFUSE) {
            el.push_back({0, off, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0}); off += 4;
            in += " float4 d : COLOR0;"; body += " o.d = i.d;";
        } else body += " o.d = 1;";
        if (fvf & D3DFVF_SPECULAR) {
            el.push_back({0, off, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 1}); off += 4;
            in += " float4 s : COLOR1;"; body += " o.s = i.s;";
        } else body += " o.s = float4(0,0,0,1);";
        int ntex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
        for (int i = 0; i < ntex; i++) {
            int fmt = (fvf >> (16 + i * 2)) & 3;
            BYTE type = fmt == 0 ? D3DDECLTYPE_FLOAT2 : fmt == 1 ? D3DDECLTYPE_FLOAT3 : fmt == 2 ? D3DDECLTYPE_FLOAT4 : D3DDECLTYPE_FLOAT1;
            WORD size = fmt == 0 ? 8 : fmt == 1 ? 12 : fmt == 2 ? 16 : 4;
            el.push_back({0, off, type, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, (BYTE)i}); off += size;
            char b[160];
            sprintf(b, " float4 t%d : TEXCOORD%d;", i, i); in += b; outs += b;
            sprintf(b, " o.t%d = i.t%d;", i, i); body += b;
        }
        el.push_back(D3DDECL_END());
        std::string src = in + " };\n" + outs + " };\n"
            "float4 c0 : register(c0);\n"   // S, vp.X, vp.Y (real, scaled)
            "float4 c1 : register(c1);\n"   // vp.W, vp.H (real, scaled)
            "O main(I i) { O o;\n"
            "  float2 px = (i.p.xy + 0.5) * c0.x - 0.5;\n"
            "  float w = i.p.w > 0 ? 1.0 / i.p.w : 1.0;\n"
            "  float2 c = float2((px.x - c0.y) / c1.x * 2 - 1, 1 - (px.y - c0.z) / c1.y * 2);\n"
            "  o.p = float4(c * w, i.p.z * w, w);\n" + body + "\n  return o; }\n";
        if (ok && g_compile) {
            ID3DBlob *code = nullptr, *err = nullptr;
            if (SUCCEEDED(g_compile(src.c_str(), src.size(), "rhw.hlsl", nullptr, nullptr, "main", "vs_2_0", 0, 0, &code, &err))) {
                m_real->CreateVertexShader((const DWORD*)code->GetBufferPointer(), &var.vs);
                m_real->CreateVertexDeclaration(el.data(), &var.decl);
            } else Log("RHW shader compile failed: %s", err ? (const char*)err->GetBufferPointer() : "?");
            if (code) code->Release();
            if (err) err->Release();
        }
        if (var.vs && !var.decl) { var.vs->Release(); var.vs = nullptr; }
        Log("Pre-transformed vertex format 0x%lx: %s", fvf, var.vs ? "scaling shader ready" : "NOT handled");
        rhwVariants.push_back(var);
        return var.vs ? &rhwVariants.back() : nullptr;
    }
    bool BeginRhwScale() {
        if (!LoadCompiler()) return false;
        RhwVariant* v = GetRhwVariant(curFVF);
        if (!v) return false;
        D3DVIEWPORT9 vp;
        m_real->GetViewport(&vp);
        float c[8] = {S, (float)vp.X, (float)vp.Y, 0, (float)vp.Width, (float)vp.Height, 0, 0};
        m_real->GetVertexShaderConstantF(0, savedVSConst, 2);   // the game's own shaders use c0/c1 too
        m_real->SetVertexShaderConstantF(0, c, 2);
        m_real->SetVertexDeclaration(v->decl);
        m_real->SetVertexShader(v->vs);
        return true;
    }
    float savedVSConst[8] = {};
    void EndRhwScale() {
        m_real->SetVertexShaderConstantF(0, savedVSConst, 2);
        m_real->SetVertexShader(curVS);
        m_real->SetFVF(curFVF);
    }
    void ReleaseRhwVariants() {
        for (auto& v : rhwVariants) {
            if (v.vs) v.vs->Release();
            if (v.decl) v.decl->Release();
        }
        rhwVariants.clear();
    }
    // XYZRHW (POSITIONT) vertices skip vertex processing even when a vertex shader is bound.
    bool IsRhwDraw() const { return (curFVF & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW; }
    // Pre-transformed (pixel-space) vertices bypass the viewport, so scale them ourselves.
    const void* ScaleRhwVerts(const void* data, UINT n, UINT stride, std::vector<BYTE>& buf) {
        buf.assign((const BYTE*)data, (const BYTE*)data + (size_t)n * stride);
        for (UINT i = 0; i < n; i++) {
            float* p = (float*)(buf.data() + (size_t)i * stride);
            p[0] = (p[0] + 0.5f) * S - 0.5f;
            p[1] = (p[1] + 0.5f) * S - 0.5f;
        }
        return buf.data();
    }
    static UINT VertexCount(D3DPRIMITIVETYPE t, UINT prims) {
        switch (t) {
            case D3DPT_POINTLIST: return prims;
            case D3DPT_LINELIST: return prims * 2;
            case D3DPT_LINESTRIP: return prims + 1;
            case D3DPT_TRIANGLELIST: return prims * 3;
            case D3DPT_TRIANGLESTRIP:
            case D3DPT_TRIANGLEFAN: return prims + 2;
            default: return 0;
        }
    }
    HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE t, UINT c, const void* d, UINT st) override {
        PrepareDraw();
        if (rtScaled && IsRhwDraw() && d) {
            std::vector<BYTE> buf;
            return m_real->DrawPrimitiveUP(t, c, ScaleRhwVerts(d, VertexCount(t, c), st, buf), st);
        }
        return m_real->DrawPrimitiveUP(t, c, d, st);
    }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE t, UINT mi, UINT nv, UINT pc, const void* id,
                                                     D3DFORMAT f, const void* vd, UINT st) override {
        PrepareDraw();
        if (rtScaled && IsRhwDraw() && vd) {
            std::vector<BYTE> buf;
            return m_real->DrawIndexedPrimitiveUP(t, mi, nv, pc, id, f, ScaleRhwVerts(vd, mi + nv, st, buf), st);
        }
        return m_real->DrawIndexedPrimitiveUP(t, mi, nv, pc, id, f, vd, st);
    }

    // Bind upscaled copies of 2D art while drawing into an enlarged target with depth off.
    void PrepareDraw() {
        if (!hires) return;
        if (rtScaled && IsRhwDraw() && !warnedRhwVB) {
            warnedRhwVB = true;
            Log("NOTE: pre-transformed draw into a hi-res target (handled for UP draws only)");
        }
        bool use = rtScaled && zEnable == D3DZB_FALSE && !compare;
        if (g_diagText && !rtScaled && curRT0 && curRT0 != backBuffer && gameTex[0]) {
            bool isGlyph = false;
            { Lock l; auto it = g_res.find(gameTex[0]); isGlyph = it != g_res.end() && it->second.glyph; }
            if (isGlyph) {
                static std::vector<void*> seen;
                if (std::find(seen.begin(), seen.end(), (void*)curRT0) == seen.end() && seen.size() < 40) {
                    seen.push_back(curRT0);
                    D3DSURFACE_DESC d = {};
                    curRT0->GetDesc(&d);
                    Log("TEXT INTO 1x TARGET %ux%u fmt %d (rt %p)", d.Width, d.Height, (int)d.Format, (void*)curRT0);
                }
            }
        }
        for (int i = 0; i < kStages; i++) {
            IDirect3DBaseTexture9* want = gameTex[i];
            if (use && want) {
                IDirect3DBaseTexture9* sh = ShadowFor(want);
                if (sh) want = sh;
            }
            if (want != boundTex[i]) {
                m_real->SetTexture(i, want);
                boundTex[i] = want;
            }
        }
    }

    IDirect3DBaseTexture9* ShadowFor(IDirect3DBaseTexture9* t) {
        Prof pr(3);
        ResInfo info;
        {
            Lock l;
            auto it = g_res.find(t);
            if (it == g_res.end() || it->second.kind != RK_ART) return nullptr;
            it->second.lastUse = frameNo;
            if (it->second.shadow && !it->second.dirty) return it->second.shadow;
            bool glyphReady = it->second.glyph && it->second.glyph->ready && g_textK >= 2;
            if (!glyphReady && shadowMsThisFrame > 4.0) {
                // Over this frame's rebuild budget: finish it in a later frame. Meanwhile keep the
                // previous copy if only the filter changed, else show the game's own texture.
                return it->second.contentDirty ? nullptr : it->second.shadow;
            }
            info = it->second;
            it->second.dirty = false;
            it->second.contentDirty = false;
        }
        double buildStart = NowMs();
        struct BudgetGuard {
            double& acc; double t;
            ~BudgetGuard() { acc += NowMs() - t; }
        } guard{shadowMsThisFrame, buildStart};
        IDirect3DTexture9* sh = info.shadow;
        UINT sw = Sc(info.w), shh = Sc(info.h);
        bool wantGlyph = info.glyph && info.glyph->ready && g_textK >= 2;
        // Art only (not text) follows the selected upscaler; "Game default" uses the original texture.
        if (!wantGlyph && g_cfg.mode == M_GAME) return nullptr;
        if (sh && wantGlyph != info.shadowIsGlyph) {
            // Switching between a rendered (upscaled) copy and a native text copy.
            {
                Lock l;
                auto it = g_res.find(t);
                if (it != g_res.end()) { g_shadowBytes -= it->second.bytes; it->second.shadow = nullptr; it->second.bytes = 0; }
            }
            sh->Release();
            sh = info.shadow = nullptr;
        }
        if (!sh) {
            HRESULT hr = wantGlyph
                ? m_real->CreateTexture(sw, shh, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &sh, nullptr)
                : m_real->CreateTexture(sw, shh, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &sh, nullptr);
            if (FAILED(hr) || !sh) return nullptr;
        }
        bool ok = wantGlyph ? FillGlyphShadow(sh, *info.glyph, sw, shh)
                            : RenderShadow((IDirect3DTexture9*)t, sh, info.w, info.h, sw, shh);
        if (!ok) {
            if (!info.shadow) sh->Release();
            return nullptr;
        }
        if (!info.shadow) {
            Lock l;
            auto it = g_res.find(t);
            if (it == g_res.end()) { sh->Release(); return nullptr; }
            it->second.shadow = sh;
            it->second.shadowIsGlyph = wantGlyph;
            it->second.bytes = sw * shh * 4;
            g_shadowBytes += it->second.bytes;
        }
        shadowsBuilt++;
        if (wantGlyph) glyphShadows++;
        return sh;
    }

    int glyphShadows = 0;
    double shadowMsThisFrame = 0;   // time spent building upscaled copies in the current frame
    // Native hi-res text: copy the engine's k-times glyph image into the top-left of the copy.
    bool FillGlyphShadow(IDirect3DTexture9* sh, const HiresGlyph& g, UINT sw, UINT shh) {
        Prof pr(5);
        if (!g.tex) return false;
        D3DLOCKED_RECT ls, lr;
        if (FAILED(g.tex->LockRect(0, &ls, nullptr, D3DLOCK_READONLY))) return false;
        if (FAILED(sh->LockRect(0, &lr, nullptr, 0))) { o_TexUnlock(g.tex, 0); return false; }
        float r = g_textK / S;   // source pixels per destination pixel (1 for whole-number scales)
        if (r < 1.01f) {
            UINT cw = min(sw, g.w), chh = min(shh, g.h);
            for (UINT y = 0; y < shh; y++) {
                DWORD* d = (DWORD*)((BYTE*)lr.pBits + (size_t)y * lr.Pitch);
                memset(d, 0, (size_t)sw * 4);
                if (y < chh) memcpy(d, (BYTE*)ls.pBits + (size_t)y * ls.Pitch, (size_t)cw * 4);
            }
        } else {
            // Area average with premultiplied alpha.
            for (UINT y = 0; y < shh; y++) {
                DWORD* d = (DWORD*)((BYTE*)lr.pBits + (size_t)y * lr.Pitch);
                float y0 = y * r, y1 = y0 + r;
                for (UINT x = 0; x < sw; x++) {
                    float x0 = x * r, x1 = x0 + r, acc[4] = {0, 0, 0, 0}, wsum = 0;
                    for (int sy = (int)y0; sy < (int)ceilf(y1); sy++) {
                        float wy = min(y1, (float)sy + 1) - max(y0, (float)sy);
                        if (wy <= 0) continue;
                        const DWORD* srow = (const DWORD*)((const BYTE*)ls.pBits + (size_t)sy * ls.Pitch);
                        for (int sx = (int)x0; sx < (int)ceilf(x1); sx++) {
                            float wx = min(x1, (float)sx + 1) - max(x0, (float)sx);
                            if (wx <= 0) continue;
                            float w = wx * wy; wsum += w;
                            if ((UINT)sx >= g.w || (UINT)sy >= g.h) continue;
                            DWORD p = srow[sx]; float a = (p >> 24) * w;
                            acc[3] += a; acc[2] += ((p >> 16) & 255) * a; acc[1] += ((p >> 8) & 255) * a; acc[0] += (p & 255) * a;
                        }
                    }
                    DWORD out = 0;
                    if (acc[3] > 0) {
                        DWORD A = (DWORD)min(255.0f, acc[3] / wsum + 0.5f);
                        out = (A << 24) | ((DWORD)min(255.0f, acc[2] / acc[3] + 0.5f) << 16) |
                              ((DWORD)min(255.0f, acc[1] / acc[3] + 0.5f) << 8) | (DWORD)min(255.0f, acc[0] / acc[3] + 0.5f);
                    }
                    d[x] = out;
                }
            }
        }
        o_TexUnlock(sh, 0);   // our own copies: skip the upload hook
        o_TexUnlock(g.tex, 0);
        return true;
    }

    bool RenderShadow(IDirect3DTexture9* src, IDirect3DTexture9* dst, UINT w, UINT h, UINT dw, UINT dh) {
        Prof pr(4);
        if (!EnsureCommon()) return false;
        // The art filter follows the F9 mode (FSR, Lanczos, ...); sharpening as for the screen upscaler.
        int art = g_cfg.mode == M_GAME ? M_LANCZOS2 : g_cfg.mode;
        bool sharpen = g_cfg.sharpen > 0 && (art == M_FSR || (g_cfg.sharpenNonFsr && art != M_NEAREST));
        // Labels and buttons with words painted in: short, wide strips.
        bool uiStrip = g_cfg.uiText && art != M_NEAREST && h <= 64 && w >= 2 * h && w <= 512;
        IDirect3DPixelShader9* psUp = nullptr;
        if (uiStrip) {
            if (!psUiText && !psUiTextFailed) {
                ID3DBlob* b = CompileShaderDefs("PS_MAIN", "ps_3_0", 300, 7, 0);
                if (b) { m_real->CreatePixelShader((const DWORD*)b->GetBufferPointer(), &psUiText); b->Release(); }
                Log("UI text filter %s", psUiText ? "ready" : "FAILED");
                psUiTextFailed = !psUiText;
            }
            psUp = psUiText;
        }
        if (!psUp) {
            IDirect3DPixelShader9*& psArt = psArtCache[art][sharpen ? 1 : 0];
            if (!psArt && !psArtFailed[art][sharpen ? 1 : 0]) {
                ID3DBlob* b = CompileShaderDefs("PS_MAIN", "ps_3_0", 300, art, sharpen ? 1 : 0);
                if (b) { m_real->CreatePixelShader((const DWORD*)b->GetBufferPointer(), &psArt); b->Release(); }
                Log("Art upscaler (%s%s) %s", kModeNames[art], sharpen ? " + sharpening" : "", psArt ? "ready" : "FAILED");
                if (!psArt) psArtFailed[art][sharpen ? 1 : 0] = true;
            }
            psUp = psArt;
        }
        if (!psUp) return false;
        float stops = 2.0f * (1.0f - g_cfg.sharpen / 100.0f);
        float sc[4] = {powf(2.0f, -stops), 1, g_uiTextEdge, 0};
        float outc[4] = {1.0f / dw, 1.0f / dh, 0, 0};
        IDirect3DSurface9 *oldRT = nullptr, *oldDS = nullptr, *dstSurf = nullptr;
        if (FAILED(dst->GetSurfaceLevel(0, &dstSurf))) return false;
        m_real->GetRenderTarget(0, &oldRT);
        m_real->GetDepthStencilSurface(&oldDS);
        saved->Capture();

        m_real->SetRenderTarget(0, dstSurf);
        m_real->SetDepthStencilSurface(nullptr);
        D3DVIEWPORT9 vp = {0, 0, dw, dh, 0.0f, 1.0f};
        m_real->SetViewport(&vp);
        SetOurStates();
        float vpc[4] = {0, 0, (float)dw, (float)dh};
        m_real->SetVertexShaderConstantF(0, vpc, 1);
        float srcc[4] = {(float)w, (float)h, 1.0f / w, 1.0f / h};
        float clampc[4] = {0.5f / w, 0.5f / h, (w - 0.5f) / w, (h - 0.5f) / h};
        m_real->SetPixelShaderConstantF(0, srcc, 1);
        m_real->SetPixelShaderConstantF(1, clampc, 1);
        m_real->SetPixelShaderConstantF(2, sc, 1);
        m_real->SetPixelShaderConstantF(3, outc, 1);
        m_real->SetTexture(0, src);
        SetFilter(D3DTEXF_POINT);
        m_real->SetPixelShader(psUp);
        UpVertex v[4] = {
            {-0.5f, -0.5f, 0, 1, 0xFFFFFFFF, 0, 0},
            {dw - 0.5f, -0.5f, 0, 1, 0xFFFFFFFF, 1, 0},
            {-0.5f, dh - 0.5f, 0, 1, 0xFFFFFFFF, 0, 1},
            {dw - 0.5f, dh - 0.5f, 0, 1, 0xFFFFFFFF, 1, 1},
        };
        HRESULT hr = m_real->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(UpVertex));

        saved->Apply();
        m_real->SetRenderTarget(0, oldRT);
        m_real->SetDepthStencilSurface(oldDS);
        ApplyViewportAndScissor();
        // Apply() restored the real texture bindings as they were before this call.
        if (oldRT) oldRT->Release();
        if (oldDS) oldDS->Release();
        dstSurf->Release();
        return SUCCEEDED(hr);
    }

    // Free shadows of destroyed textures, and keep VRAM use under the budget.
    // Render queued hi-res characters in spare frame time (budget ~3 ms per frame), then swap them in.
    // The art filter changed: rebuild every upscaled art copy (native text copies stay).
    void MarkAllArtDirty() {
        Lock l;
        for (auto& kv : g_res)
            if (kv.second.kind == RK_ART && !kv.second.shadowIsGlyph) kv.second.dirty = true;
    }

    void HousekeepShadows() {
        std::vector<IUnknown*> dead;
        {
            Lock l;
            dead.swap(g_pendingRelease);
            unsigned long long budget = (unsigned long long)g_cfg.shadowBudgetMB << 20;
            while (g_shadowBytes > budget) {
                void* oldest = nullptr;
                DWORD oldestUse = 0xFFFFFFFF;
                for (auto& kv : g_res)
                    if (kv.second.shadow && kv.second.lastUse + 2 < frameNo && kv.second.lastUse < oldestUse) {
                        oldest = kv.first;
                        oldestUse = kv.second.lastUse;
                    }
                if (!oldest) break;
                ResInfo& r = g_res[oldest];
                dead.push_back(r.shadow);
                g_shadowBytes -= r.bytes;
                r.shadow = nullptr;
                r.bytes = 0;
                r.dirty = true;
            }
        }
        for (auto* d : dead) {
            for (int i = 0; i < kStages; i++)
                if (boundTex[i] == (IDirect3DBaseTexture9*)d) { m_real->SetTexture(i, gameTex[i]); boundTex[i] = gameTex[i]; }
            d->Release();
        }
    }

    bool EnsureCommon() {
        if (!vs) {
            ID3DBlob* b = CompileShader("VS_MAIN", "vs_3_0", 0);
            if (!b || FAILED(m_real->CreateVertexShader((const DWORD*)b->GetBufferPointer(), &vs))) {
                if (b) b->Release();
                initFailed = true;
                return false;
            }
            b->Release();
        }
        if (!decl) {
            D3DVERTEXELEMENT9 el[] = {
                {0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
                {0, 16, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0},
                {0, 20, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
                D3DDECL_END()};
            if (FAILED(m_real->CreateVertexDeclaration(el, &decl))) { initFailed = true; return false; }
        }
        if (!saved && FAILED(m_real->CreateStateBlock(D3DSBT_ALL, &saved))) { saved = nullptr; return false; }
        return true;
    }

    IDirect3DPixelShader9* GetPS(int mode) {
        IDirect3DPixelShader9** slot = mode == 100 ? &psRcas : mode == 200 ? &psOsd : &ps[mode];
        if (*slot) return *slot;
        if (mode < M_COUNT && psFailed[mode]) return nullptr;
        DWORD t0 = GetTickCount();
        ID3DBlob* b = CompileShader("PS_MAIN", "ps_3_0", mode);
        if (b) {
            m_real->CreatePixelShader((const DWORD*)b->GetBufferPointer(), slot);
            b->Release();
        }
        if (!*slot && mode < M_COUNT) psFailed[mode] = true;
        Log("Pixel shader %d %s (%lu ms)", mode, *slot ? "ready" : "FAILED", GetTickCount() - t0);
        return *slot;
    }

    void SetOurStates() {
        IDirect3DDevice9* d = m_real;
        d->SetRenderState(D3DRS_ZENABLE, FALSE);
        d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        d->SetRenderState(D3DRS_FOGENABLE, FALSE);
        d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        d->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
        d->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        d->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        d->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
        d->SetVertexDeclaration(decl);
        d->SetVertexShader(vs);
    }

    void SetFilter(DWORD f) {
        m_real->SetSamplerState(0, D3DSAMP_MINFILTER, f);
        m_real->SetSamplerState(0, D3DSAMP_MAGFILTER, f);
    }

    bool DrawUpscaled(int mode, UINT start) {
        if (!EnsureCommon()) return false;
        IDirect3DPixelShader9* mainPS = GetPS(mode);
        if (!mainPS) return false;

        {
            // 1:1 copy (normal 1280x720 window): nothing to upscale, let the game draw it.
            D3DVIEWPORT9 v;
            m_real->GetViewport(&v);
            // With the hi-res pipeline the source is already at screen resolution.
            float k = IsScaledTexture(curTex0) ? S : 1.0f;
            if (v.Width <= (DWORD)(g_cfg.baseW * k + 1) && v.Height <= (DWORD)(g_cfg.baseH * k + 1)) return false;
        }
        bool sharpen = g_cfg.sharpen > 0 && (mode == M_FSR || (g_cfg.sharpenNonFsr && mode != M_NEAREST));
        IDirect3DPixelShader9* rcasPS = sharpen ? GetPS(100) : nullptr;
        if (sharpen && !rcasPS) sharpen = false;

        D3DSURFACE_DESC bbDesc;
        backBuffer->GetDesc(&bbDesc);
        if (sharpen && (!temp || tempW != bbDesc.Width || tempH != bbDesc.Height)) {
            if (temp) temp->Release();
            temp = nullptr;
            if (FAILED(m_real->CreateTexture(bbDesc.Width, bbDesc.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                                             D3DPOOL_DEFAULT, &temp, nullptr))) {
                temp = nullptr;
                sharpen = false;
            } else {
                tempW = bbDesc.Width;
                tempH = bbDesc.Height;
                Log("Created %ux%u sharpening buffer", tempW, tempH);
            }
        }

        IDirect3DTexture9* src = (IDirect3DTexture9*)curTex0;
        D3DSURFACE_DESC sd;
        src->GetLevelDesc(0, &sd);
        float k = IsScaledTexture(curTex0) ? S : 1.0f;
        float cw = min((float)Sc(g_cfg.baseW) * (k / S), (float)sd.Width);
        float ch = min((float)Sc(g_cfg.baseH) * (k / S), (float)sd.Height);
        if (k == 1.0f) { cw = (float)min((UINT)g_cfg.baseW, sd.Width); ch = (float)min((UINT)g_cfg.baseH, sd.Height); }

        D3DVIEWPORT9 vp;
        m_real->GetViewport(&vp);

        saved->Capture();
        SetOurStates();

        float vpc[4] = {(float)vp.X, (float)vp.Y, (float)vp.Width, (float)vp.Height};
        m_real->SetVertexShaderConstantF(0, vpc, 1);
        float srcc[4] = {(float)sd.Width, (float)sd.Height, 1.0f / sd.Width, 1.0f / sd.Height};
        float clampc[4] = {0.5f / sd.Width, 0.5f / sd.Height, (cw - 0.5f) / sd.Width, (ch - 0.5f) / sd.Height};
        m_real->SetPixelShaderConstantF(0, srcc, 1);
        m_real->SetPixelShaderConstantF(1, clampc, 1);
        m_real->SetTexture(0, src);
        SetFilter(mode == M_BILINEAR ? D3DTEXF_LINEAR : D3DTEXF_POINT);
        m_real->SetPixelShader(mainPS);

        IDirect3DSurface9* tempSurf = nullptr;
        if (sharpen) {
            temp->GetSurfaceLevel(0, &tempSurf);
            m_real->SetRenderTarget(0, tempSurf);
            m_real->SetViewport(&vp);
            m_real->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
        }

        // Draw the game's own quad (its vertex buffer is still bound) with our shaders.
        HRESULT hr = m_real->DrawPrimitive(D3DPT_TRIANGLESTRIP, start, 2);

        if (sharpen) {
            m_real->SetRenderTarget(0, backBuffer);
            m_real->SetViewport(&vp);
            float tc[4] = {(float)tempW, (float)tempH, 1.0f / tempW, 1.0f / tempH};
            // Map 0..100% onto RCAS "stops": 100% = 0 stops (max), 0% = 2 stops (soft).
            float stops = 2.0f * (1.0f - g_cfg.sharpen / 100.0f);
            float sc[4] = {powf(2.0f, -stops), 1, 0, 0};
            m_real->SetPixelShaderConstantF(0, tc, 1);
            m_real->SetPixelShaderConstantF(2, sc, 1);
            m_real->SetTexture(0, temp);
            SetFilter(D3DTEXF_POINT);
            m_real->SetPixelShader(rcasPS);
            hr = m_real->DrawPrimitive(D3DPT_TRIANGLESTRIP, start, 2);
            tempSurf->Release();
        }

        saved->Apply();
        m_real->SetRenderTarget(0, backBuffer);
        m_real->SetViewport(&vp);

        if (replacedFrames++ == 0)
            Log("Upscaling active: %s, source %ux%u (content %.0fx%.0f) -> %ux%u, sharpen=%d",
                kModeNames[mode], sd.Width, sd.Height, cw, ch, bbDesc.Width, bbDesc.Height, sharpen ? g_cfg.sharpen : 0);
        return SUCCEEDED(hr);
    }

    // ---- hotkeys + on-screen display
    // Key presses arrive through the subclassed game window (see HotkeyWndProc) and are
    // queued here, so even very short taps are never missed.
    void PollKeys() {
        LONG ev;
        while ((ev = TakeKeyEvent()) != 0) HandleKey(ev & 0xFFFF, (ev & 0x10000) != 0);
    }

    void HandleKey(int vk, bool shift) {
        if (vk == g_cfg.keyMode) {
            g_cfg.mode = (g_cfg.mode + (shift ? M_COUNT - 1 : 1)) % M_COUNT;
            compare = false;
            IniPut("Mode", g_cfg.mode);
            if (hires) MarkAllArtDirty();
            Log("Mode -> %s", kModeNames[g_cfg.mode]);
            replacedFrames = 0;
            ShowOsd();
        }
        if (vk == g_cfg.keySharpen) {
            g_cfg.sharpen += shift ? -10 : 10;
            if (g_cfg.sharpen > 100) g_cfg.sharpen = 0;
            if (g_cfg.sharpen < 0) g_cfg.sharpen = 100;
            IniPut("Sharpen", g_cfg.sharpen);
            if (hires) MarkAllArtDirty();
            ShowOsd();
        }
        if (vk == g_cfg.keyCompare) {
            compare = !compare;
            ShowOsd();
        }
        if (vk == g_cfg.keyShot) TakeScreenshot();
    }

    // Shrinks the finished frame on the GPU (halving steps keep it sharp and alias-free), reads it
    // back once, and hands the pixels to a background thread for saving.
    void TakeScreenshot() {
        if (!backBuffer) return;
        D3DSURFACE_DESC bd;
        backBuffer->GetDesc(&bd);
        UINT oh = g_cfg.shotHeight > 0 && (UINT)g_cfg.shotHeight < bd.Height ? (UINT)g_cfg.shotHeight : bd.Height;
        UINT ow = (UINT)((unsigned long long)bd.Width * oh / bd.Height) & ~1u;
        if (oh != bd.Height) oh &= ~1u;
        std::vector<IDirect3DSurface9*> tmp;
        IDirect3DSurface9* cur = backBuffer;
        UINT cw = bd.Width, ch = bd.Height;
        bool ok = true;
        do {
            UINT nw = max(ow, cw / 2), nh = max(oh, ch / 2);
            IDirect3DSurface9* next = nullptr;
            if (FAILED(m_real->CreateRenderTarget(nw, nh, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &next, nullptr)) ||
                FAILED(m_real->StretchRect(cur, nullptr, next, nullptr, D3DTEXF_LINEAR))) {
                if (next) next->Release();
                ok = false;
                break;
            }
            tmp.push_back(next);
            cur = next;
            cw = nw;
            ch = nh;
        } while (cw != ow || ch != oh);
        IDirect3DSurface9* sys = nullptr;
        D3DLOCKED_RECT lr;
        auto* job = new ShotJob;
        if (ok && SUCCEEDED(m_real->CreateOffscreenPlainSurface(ow, oh, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr)) &&
            SUCCEEDED(m_real->GetRenderTargetData(cur, sys)) && SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
            job->w = ow;
            job->h = oh;
            job->px.resize((size_t)ow * oh);
            for (UINT y = 0; y < oh; y++) memcpy(&job->px[(size_t)y * ow], (BYTE*)lr.pBits + (size_t)y * lr.Pitch, ow * 4);
            sys->UnlockRect();
        } else {
            ok = false;
        }
        if (sys) sys->Release();
        for (auto* t : tmp) t->Release();
        wchar_t dir[MAX_PATH];
        if (ok && !ScreenshotFolder(dir)) ok = false;
        if (!ok) {
            delete job;
            Log("Screenshot FAILED (could not read the frame or create the folder)");
            if (g_cfg.osd || g_cfg.shotNotify) { BuildOsdTexture("Screenshot failed", "See RewriteUpscale.log"); osdUntil = GetTickCount() + 2500; }
            return;
        }
        SYSTEMTIME t;
        GetLocalTime(&t);
        _snwprintf(job->path, MAX_PATH, L"%s\\RewritePlus_%04d-%02d-%02d_%02d-%02d-%02d-%03d.png", dir, t.wYear, t.wMonth, t.wDay,
                   t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        job->clip = g_cfg.shotClipboard != 0;
        HANDLE th = CreateThread(nullptr, 0, ShotThread, job, 0, nullptr);
        if (th) CloseHandle(th); else delete job;
        if (g_cfg.osd || g_cfg.shotNotify) {
            char l1[96], l2[MAX_PATH * 2];
            sprintf(l1, "Screenshot %ux%u%s", ow, oh, g_cfg.shotClipboard ? "  (copied to clipboard)" : "");
            WideCharToMultiByte(CP_ACP, 0, dir, -1, l2, sizeof(l2), nullptr, nullptr);
            BuildOsdTexture(l1, l2);
            osdUntil = GetTickCount() + 2000;
        }
    }

    static void KeyName(int vk, char* out) {
        if (vk >= VK_F1 && vk <= VK_F24) sprintf(out, "F%d", vk - VK_F1 + 1);
        else {
            UINT sc = MapVirtualKeyA(vk, MAPVK_VK_TO_VSC);
            if (!sc || !GetKeyNameTextA((LONG)(sc << 16), out, 16)) sprintf(out, "key %d", vk);
        }
    }

    void ShowOsd() {
        if (!g_cfg.osd) return;
        char line1[128], line2[128];
        int mode = compare ? M_GAME : g_cfg.mode;
        if (hires && backBuffer) {
            D3DSURFACE_DESC bd;
            backBuffer->GetDesc(&bd);
            if (compare) sprintf(line1, "Native %ux%u  |  Art + text: game default [compare]", bd.Width, bd.Height);
            else sprintf(line1, "Native %ux%u  |  Art: %s  |  Text: %s", bd.Width, bd.Height,
                         g_cfg.mode == M_GAME ? "game default" : kModeNames[g_cfg.mode], g_textK >= 2 ? "native 4K" : "upscaled");
        } else {
            sprintf(line1, "Upscaler: %s%s", kModeNames[mode], compare ? "  [compare]" : "");
        }
        bool sh = mode == M_FSR || (g_cfg.sharpenNonFsr && mode != M_NEAREST && mode != M_GAME);
        char k1[16], k2[16], k3[16], keys[96];
        KeyName(g_cfg.keyMode, k1);
        KeyName(g_cfg.keySharpen, k2);
        KeyName(g_cfg.keyCompare, k3);
        sprintf(keys, "%s mode / %s sharpen / %s compare", k1, k2, k3);
        if (sh) sprintf(line2, "Sharpen: %d%%    %s", g_cfg.sharpen, keys);
        else sprintf(line2, "%s", keys);
        BuildOsdTexture(line1, line2);
        osdUntil = GetTickCount() + 2500;
    }

    void BuildOsdTexture(const char* l1, const char* l2) {
        const int W = 1024, H = 96;
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = W;
        bi.bmiHeader.biHeight = -H;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp) { DeleteDC(dc); return; }
        HGDIOBJ oldBmp = SelectObject(dc, bmp);
        memset(bits, 0, W * H * 4);
        HFONT f1 = CreateFontA(40, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Segoe UI");
        HFONT f2 = CreateFontA(28, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Segoe UI");
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        HGDIOBJ oldF = SelectObject(dc, f1);
        TextOutA(dc, 20, 6, l1, (int)strlen(l1));
        SelectObject(dc, f2);
        TextOutA(dc, 20, 54, l2, (int)strlen(l2));
        SelectObject(dc, oldF);
        DeleteObject(f1);
        DeleteObject(f2);
        GdiFlush();

        if (!osdTex) {
            if (FAILED(m_real->CreateTexture(W, H, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &osdTex, nullptr))) osdTex = nullptr;
        }
        D3DLOCKED_RECT lr;
        if (osdTex && SUCCEEDED(osdTex->LockRect(0, &lr, nullptr, 0))) {
            for (int y = 0; y < H; y++) {
                const BYTE* s = (const BYTE*)bits + y * W * 4;
                DWORD* d = (DWORD*)((BYTE*)lr.pBits + y * lr.Pitch);
                for (int x = 0; x < W; x++) {
                    int lum = max<int>(s[x * 4 + 0], max<int>(s[x * 4 + 1], s[x * 4 + 2]));
                    int a = 150 + lum * 105 / 255;   // dark translucent panel with white text
                    d[x] = ((DWORD)a << 24) | (lum << 16) | (lum << 8) | lum;
                }
            }
            osdTex->UnlockRect(0);
            osdW = W;
            osdH = H;
        }
        SelectObject(dc, oldBmp);
        DeleteObject(bmp);
        DeleteDC(dc);
    }

    void DrawOsd() {
        if (!osdTex || GetTickCount() > osdUntil || !backBuffer) return;
        if (!EnsureCommon()) return;
        IDirect3DPixelShader9* p = GetPS(200);
        if (!p) return;
        D3DSURFACE_DESC bb;
        backBuffer->GetDesc(&bb);
        float scale = bb.Height / 1440.0f;
        if (scale < 0.5f) scale = 0.5f;
        float x0 = 30 * scale, y0 = 30 * scale, w = osdW * scale, h = osdH * scale;
        GameVertex v[4] = {
            {x0 - 0.5f, y0 - 0.5f, 0, 1, 0xFFFFFFFF, 0, 0},
            {x0 + w - 0.5f, y0 - 0.5f, 0, 1, 0xFFFFFFFF, 1, 0},
            {x0 - 0.5f, y0 + h - 0.5f, 0, 1, 0xFFFFFFFF, 0, 1},
            {x0 + w - 0.5f, y0 + h - 0.5f, 0, 1, 0xFFFFFFFF, 1, 1},
        };
        IDirect3DSurface9* oldRT = nullptr;
        m_real->GetRenderTarget(0, &oldRT);
        saved->Capture();
        m_real->SetRenderTarget(0, backBuffer);
        D3DVIEWPORT9 vp = {0, 0, bb.Width, bb.Height, 0, 1};
        m_real->SetViewport(&vp);
        SetOurStates();
        m_real->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        m_real->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        m_real->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        m_real->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
        float vpc[4] = {0, 0, (float)bb.Width, (float)bb.Height};
        m_real->SetVertexShaderConstantF(0, vpc, 1);
        m_real->SetTexture(0, osdTex);
        SetFilter(D3DTEXF_LINEAR);
        m_real->SetPixelShader(p);
        if (SUCCEEDED(m_real->BeginScene())) {
            m_real->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(GameVertex));
            m_real->EndScene();
        }
        saved->Apply();
        if (oldRT) {
            m_real->SetRenderTarget(0, oldRT);
            oldRT->Release();
        }
    }

    // Pick up edits to RewriteUpscale.ini while the game is running.
    FILETIME iniTime = {};
    DWORD nextIniCheck = 0;
    void CheckIniChanged() {
        DWORD now = GetTickCount();
        if (now < nextIniCheck) return;
        nextIniCheck = now + 500;
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (!GetFileAttributesExA(g_iniPath, GetFileExInfoStandard, &fa)) return;
        if (CompareFileTime(&fa.ftLastWriteTime, &iniTime) == 0) return;
        bool first = iniTime.dwLowDateTime == 0 && iniTime.dwHighDateTime == 0;
        iniTime = fa.ftLastWriteTime;
        if (first) return;
        int oldMode = g_cfg.mode, oldSharpen = g_cfg.sharpen, oldUi = g_cfg.uiText;
        LoadConfig();
        if (g_cfg.mode != oldMode || g_cfg.sharpen != oldSharpen || g_cfg.uiText != oldUi) {
            Log("Settings reloaded from ini: %s, sharpen %d", kModeNames[g_cfg.mode], g_cfg.sharpen);
            if (hires) MarkAllArtDirty();
            replacedFrames = 0;
            compare = false;
            ShowOsd();
        }
    }

    HRESULT STDMETHODCALLTYPE Present(const RECT* s, const RECT* d, HWND w, const RGNDATA* rg) override {
        IntroTick();
        if (traceFrames) traceFrames--;
        if ((frameNo % 30) == 0) {
            char tp[MAX_PATH];
            sprintf(tp, "%srewrite_trace", g_dir);
            if (GetFileAttributesA(tp) != INVALID_FILE_ATTRIBUTES) { DeleteFileA(tp); traceFrames = 1; Log("==== draw trace"); }
        }
        CheckIniChanged();
        PollKeys();
        DrawOsd();
        if (!g_introWarp) LimitFrameRate();
        double tp = NowMs();
        HRESULT hr = m_real->Present(s, d, w, rg);
        g_prof[6] += NowMs() - tp;
        frameNo++;
        shadowMsThisFrame = 0;
        {
            static double lastLog, lastFrame;
            double now = NowMs();
            if (lastFrame) { double gap = now - lastFrame; if (gap > g_prof[7]) g_prof[7] = gap; }
            lastFrame = now;
            static int frames;
            frames++;
            if (now - lastLog > 2000) {
                if (lastLog && g_prof[7] > 50)   // only report real hitches
                    Log("PROF %.0f fps | charSprite %.0f glyph %.0f match %.0f shadowFor %.0f render %.0f fill %.0f present %.0f | worst frame %.0f ms",
                        frames * 1000.0 / (now - lastLog), g_prof[0], g_prof[1], g_prof[2], g_prof[3], g_prof[4], g_prof[5], g_prof[6], g_prof[7]);
                else if (lastLog && g_cfg.fpsLog)
                    Log("FPS %.1f (cap %d), worst frame %.1f ms", frames * 1000.0 / (now - lastLog), g_cfg.fpsLimit, g_prof[7]);
                for (double& x : g_prof) x = 0;
                frames = 0;
                lastLog = now;
            }
        }
        if (hires) {
            HousekeepShadows();
            static int lastLoggedBuilt = -1;
            if ((frameNo % 1200) == 0 && shadowsBuilt != lastLoggedBuilt) {   // only when something changed
                lastLoggedBuilt = shadowsBuilt;
                Lock l;
                Log("Hi-res stats: %llu MB of upscaled art, %d copies built (%d native text), %u tracked; glyphs %d rendered / %d linked",
                    g_shadowBytes >> 20, shadowsBuilt, glyphShadows, (unsigned)g_res.size(), g_glyphsRendered, g_glyphLinks);
            }
        }
        return hr;
    }
};

class UpscaleD3D : public Direct3D9Base {
public:
    ULONG refs = 1;
    explicit UpscaleD3D(IDirect3D9* r) : Direct3D9Base(r) {}
    ULONG STDMETHODCALLTYPE AddRef() override { ++refs; return m_real->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = m_real->Release();
        if (--refs == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDirect3D9) { AddRef(); *ppv = this; return S_OK; }
        return m_real->QueryInterface(riid, ppv);
    }
    HRESULT STDMETHODCALLTYPE CreateDevice(UINT a, D3DDEVTYPE t, HWND fw, DWORD bf, D3DPRESENT_PARAMETERS* pp,
                                           IDirect3DDevice9** out) override {
        IDirect3DDevice9* real = nullptr;
        // A "pure" device can't report its state back, which our save/restore of state needs.
        bf &= ~D3DCREATE_PUREDEVICE;
        HRESULT hr = m_real->CreateDevice(a, t, fw, bf, pp, &real);
        HWND h = pp && pp->hDeviceWindow ? pp->hDeviceWindow : fw;
        RECT rc = {};
        if (h) GetClientRect(h, &rc);
        Log("CreateDevice windowed=%d window %ldx%ld -> 0x%08lx", pp ? pp->Windowed : -1, rc.right, rc.bottom, hr);
        if (FAILED(hr) || !real) { *out = nullptr; return hr; }
        UINT bw = pp && pp->BackBufferWidth ? pp->BackBufferWidth : (UINT)rc.right;
        UINT bh = pp && pp->BackBufferHeight ? pp->BackBufferHeight : (UINT)rc.bottom;
        float scale = 1.0f;
        if (g_cfg.renderScale && g_cfg.baseW > 0 && g_cfg.baseH > 0)
            scale = min((float)bw / g_cfg.baseW, (float)bh / g_cfg.baseH);
        if (scale > 4.0f) scale = 4.0f;
        if (scale < 1.0f) scale = 1.0f;
        *out = new UpscaleDevice(real, this, h, scale);
        AddRef();
        return hr;
    }
};

// ------------------------------------------------------------------ exports / entry
static HMODULE RealD3D9() {
    static HMODULE h;
    if (!h) {
        char p[MAX_PATH];
        GetSystemDirectoryA(p, MAX_PATH);
        strcat(p, "\\d3d9.dll");
        h = LoadLibraryA(p);
    }
    return h;
}

extern "C" IDirect3D9* WINAPI Direct3DCreate9(UINT sdk) {
    typedef IDirect3D9*(WINAPI * Fn)(UINT);
    Fn f = (Fn)GetProcAddress(RealD3D9(), "Direct3DCreate9");
    IDirect3D9* r = f ? f(sdk) : nullptr;
    if (!r) { Log("ERROR: real Direct3DCreate9 failed"); return nullptr; }
    StartPrecompile();
    return new UpscaleD3D(r);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&g_cs);
        InitializeCriticalSection(&g_shaderCs);
        InitializeCriticalSection(&g_timeCs);
        GetModuleFileNameA(NULL, g_dir, MAX_PATH);
        char* s = strrchr(g_dir, '\\');
        if (s) s[1] = 0;
        sprintf(g_iniPath, "%sRewriteUpscale.ini", g_dir);
        LoadConfig();
        Log("RewriteUpscale loaded. Mode=%s Sharpen=%d DpiAware=%d", kModeNames[g_cfg.mode], g_cfg.sharpen, g_cfg.dpiAware);
        if (g_cfg.dpiAware) {
            typedef BOOL(WINAPI * Fn)(HANDLE);
            Fn f = (Fn)GetProcAddress(GetModuleHandleA("user32.dll"), "SetProcessDpiAwarenessContext");
            BOOL ok = f ? f((HANDLE)-4 /* PER_MONITOR_AWARE_V2 */) : FALSE;
            Log("DPI awareness %s", ok ? "enabled" : "not changed");
        }
        g_diagText = IniInt("DiagText", 0) != 0;
        InstallSiglusHooks();
    }
    return TRUE;
}
