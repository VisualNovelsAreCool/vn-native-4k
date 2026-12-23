// Probe build: pure pass-through d3d9 proxy that logs how the game uses D3D9.
#include <initguid.h>
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include "d3d9_base.h"

static FILE* g_log;
static void Log(const char* fmt, ...) {
    if (!g_log) {
        char p[MAX_PATH]; GetModuleFileNameA(NULL, p, MAX_PATH);
        char* s = strrchr(p, '\\'); if (s) s[1] = 0;
        strcat(p, "d3d9_probe.log");
        g_log = fopen(p, "w");
        if (!g_log) return;
    }
    va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a);
    fputc('\n', g_log); fflush(g_log);
}

static void LogPP(const char* tag, const D3DPRESENT_PARAMETERS* pp) {
    Log("%s: BB %ux%u fmt=%d count=%u MS=%d/%u swap=%d hwnd=%p windowed=%d autoDS=%d dsfmt=%d flags=0x%x refresh=%u interval=0x%x",
        tag, pp->BackBufferWidth, pp->BackBufferHeight, pp->BackBufferFormat, pp->BackBufferCount,
        pp->MultiSampleType, pp->MultiSampleQuality, pp->SwapEffect, pp->hDeviceWindow, pp->Windowed,
        pp->EnableAutoDepthStencil, pp->AutoDepthStencilFormat, pp->Flags,
        pp->FullScreen_RefreshRateInHz, pp->PresentationInterval);
    HWND h = pp->hDeviceWindow;
    if (h) {
        RECT rc; GetClientRect(h, &rc);
        RECT wr; GetWindowRect(h, &wr);
        Log("   window client %ldx%ld, window rect (%ld,%ld)-(%ld,%ld) style=0x%lx",
            rc.right, rc.bottom, wr.left, wr.top, wr.right, wr.bottom, GetWindowLongA(h, GWL_STYLE));
    }
}


static char g_trig[MAX_PATH];
static void* PatchIat(HMODULE mod, const char* dll, const char* func, void* hook) {
    BYTE* base = (BYTE*)mod;
    auto dos = (IMAGE_DOS_HEADER*)base;
    auto nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; ++imp) {
        if (_stricmp((char*)(base + imp->Name), dll)) continue;
        auto names = (IMAGE_THUNK_DATA*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        auto addrs = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++addrs) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto ibn = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (strcmp((char*)ibn->Name, func)) continue;
            void* orig = (void*)addrs->u1.Function;
            DWORD old; VirtualProtect(&addrs->u1.Function, 4, PAGE_READWRITE, &old);
            addrs->u1.Function = (ULONG_PTR)hook;
            VirtualProtect(&addrs->u1.Function, 4, old, &old);
            return orig;
        }
    }
    return nullptr;
}
static int (WINAPI* oMessageBoxW)(HWND, LPCWSTR, LPCWSTR, UINT);
static int WINAPI hMessageBoxW(HWND h, LPCWSTR t, LPCWSTR c, UINT f) {
    char u[2048]; WideCharToMultiByte(CP_UTF8, 0, t ? t : L"", -1, u, sizeof u, 0, 0);
    Log("MessageBoxW flags=0x%x ret=%p: %s", f, __builtin_return_address(0), u);
    if (t && wcsstr(t, L"8B06404B08A07E05B093")) return IDOK; // "見つかりません"
    return oMessageBoxW(h, t, c, f);
}
static DWORD (WINAPI* oGGOW)(HDC, UINT, UINT, LPGLYPHMETRICS, DWORD, LPVOID, const MAT2*);
static DWORD WINAPI hGGOW(HDC dc, UINT ch, UINT fmt, LPGLYPHMETRICS gm, DWORD cb, LPVOID buf, const MAT2* m) {
    DWORD r = oGGOW(dc, ch, fmt, gm, cb, buf, m);
    static int n; if (n++ < 400) {
        LOGFONTW lf{}; GetObjectW(GetCurrentObject(dc, OBJ_FONT), sizeof lf, &lf);
        char face[64]; WideCharToMultiByte(CP_UTF8, 0, lf.lfFaceName, -1, face, 64, 0, 0);
        Log("GGOW ch=%u fmt=%u cb=%lu r=%lu bb=%ux%u org=%ld,%ld inc=%d font h=%ld w=%ld wt=%ld q=%d '%s' ret=%p mat=%d", ch, fmt, cb, r,
            gm ? gm->gmBlackBoxX : 0, gm ? gm->gmBlackBoxY : 0, gm ? gm->gmptGlyphOrigin.x : 0, gm ? gm->gmptGlyphOrigin.y : 0, gm ? gm->gmCellIncX : 0,
            lf.lfHeight, lf.lfWidth, lf.lfWeight, lf.lfQuality, face, __builtin_return_address(0), m ? m->eM11.value : -1);
    }
    return r;
}
static DWORD (WINAPI* oGGOA)(HDC, UINT, UINT, LPGLYPHMETRICS, DWORD, LPVOID, const MAT2*);
static DWORD WINAPI hGGOA(HDC dc, UINT ch, UINT fmt, LPGLYPHMETRICS gm, DWORD cb, LPVOID buf, const MAT2* m) {
    static int n; if (n++ < 50) Log("GGOA ch=%u fmt=%u ret=%p", ch, fmt, __builtin_return_address(0));
    return oGGOA(dc, ch, fmt, gm, cb, buf, m);
}
static BOOL (WINAPI* oTextOutW)(HDC, int, int, LPCWSTR, int);
static BOOL WINAPI hTextOutW(HDC dc, int x, int y, LPCWSTR s, int c) {
    static int n; if (n++ < 50) { char u[256]; int k = WideCharToMultiByte(CP_UTF8, 0, s, c, u, 255, 0, 0); u[k] = 0; Log("TextOutW %d,%d '%s' ret=%p", x, y, u, __builtin_return_address(0)); }
    return oTextOutW(dc, x, y, s, c);
}
static BOOL (WINAPI* oExtTextOutW)(HDC, int, int, UINT, const RECT*, LPCWSTR, UINT, const INT*);
static BOOL WINAPI hExtTextOutW(HDC dc, int x, int y, UINT o, const RECT* r, LPCWSTR s, UINT c, const INT* d) {
    static int n; if (n++ < 50) { char u[256]; int k = WideCharToMultiByte(CP_UTF8, 0, s, c, u, 255, 0, 0); u[k] = 0; Log("ExtTextOutW %d,%d '%s' ret=%p", x, y, u, __builtin_return_address(0)); }
    return oExtTextOutW(dc, x, y, o, r, s, c, d);
}
static HFONT (WINAPI* oCFIW)(const LOGFONTW*);
static HFONT WINAPI hCFIW(const LOGFONTW* lf) {
    char face[64]; WideCharToMultiByte(CP_UTF8, 0, lf->lfFaceName, -1, face, 64, 0, 0);
    static int n; if (n++ < 100) Log("CreateFontIndirectW h=%ld w=%ld wt=%ld q=%d '%s' ret=%p", lf->lfHeight, lf->lfWidth, lf->lfWeight, lf->lfQuality, face, __builtin_return_address(0));
    return oCFIW(lf);
}
static void InstallHooks() {
    static bool done; if (done) return; done = true;
    HMODULE exe = GetModuleHandleA(NULL);
    Log("exe base %p", exe);
    GetModuleFileNameA(NULL, g_trig, MAX_PATH); strcpy(strrchr(g_trig, 92) + 1, "probe_trace");
    oMessageBoxW = (decltype(oMessageBoxW))PatchIat(exe, "USER32.dll", "MessageBoxW", (void*)hMessageBoxW);
    oGGOW = (decltype(oGGOW))PatchIat(exe, "GDI32.dll", "GetGlyphOutlineW", (void*)hGGOW);
    oGGOA = (decltype(oGGOA))PatchIat(exe, "GDI32.dll", "GetGlyphOutlineA", (void*)hGGOA);
    oTextOutW = (decltype(oTextOutW))PatchIat(exe, "GDI32.dll", "TextOutW", (void*)hTextOutW);
    oExtTextOutW = (decltype(oExtTextOutW))PatchIat(exe, "GDI32.dll", "ExtTextOutW", (void*)hExtTextOutW);
    oCFIW = (decltype(oCFIW))PatchIat(exe, "GDI32.dll", "CreateFontIndirectW", (void*)hCFIW);
    Log("hooks: mb=%p ggow=%p", oMessageBoxW, oGGOW);
}
BOOL WINAPI DllMain(HINSTANCE, DWORD r, LPVOID) { if (r == DLL_PROCESS_ATTACH) InstallHooks(); return TRUE; }


static HRESULT (STDMETHODCALLTYPE* oLockRect)(IDirect3DTexture9*, UINT, D3DLOCKED_RECT*, const RECT*, DWORD);
static HRESULT STDMETHODCALLTYPE hLockRect(IDirect3DTexture9* t, UINT lv, D3DLOCKED_RECT* lr, const RECT* r, DWORD fl) {
    D3DSURFACE_DESC d; t->GetLevelDesc(lv, &d);
    if (d.Width <= 64 && d.Height <= 64) {
        uintptr_t base = (uintptr_t)GetModuleHandleA(0);
        uintptr_t* sp = (uintptr_t*)__builtin_frame_address(0);
        char b[512]; int o = sprintf(b, "lock %ux%u:", d.Width, d.Height); int k = 0;
        for (int i = 0; i < 400 && k < 14; i++) { uintptr_t v = sp[i]; if (v > base + 0x1000 && v < base + 0x6a4000) { o += sprintf(b + o, " %x", (unsigned)(v - base + 0x400000)); k++; } }
        static unsigned seen[512]; static int ns; unsigned hsh = 5381; for (char* c = b + 12; *c; c++) hsh = hsh * 33 + *c;
        bool f = false; for (int i = 0; i < ns; i++) if (seen[i] == hsh) f = true;
        if (!f && ns < 512) { seen[ns++] = hsh; Log("%s", b); }
    }
    return oLockRect(t, lv, lr, r, fl);
}
static void HookTexVtbl(IDirect3DTexture9* t) {
    if (oLockRect || !t) return;
    void** vt = *(void***)t; DWORD old;
    VirtualProtect(&vt[19], 4, PAGE_READWRITE, &old);
    oLockRect = (decltype(oLockRect))vt[19]; vt[19] = (void*)hLockRect;
    VirtualProtect(&vt[19], 4, old, &old);
    Log("hooked LockRect");
}

static int g_frame;
static int g_presentLogs;

class ProbeDevice : public Direct3DDevice9Base {
public:
    ULONG refs = 1;
    IDirect3D9* parent;
    ProbeDevice(IDirect3DDevice9* r, IDirect3D9* p) : Direct3DDevice9Base(r), parent(p) {}
    ULONG STDMETHODCALLTYPE AddRef() override { ++refs; return m_real->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = m_real->Release();
        if (--refs == 0) { Log("device released (real=%lu)", r); delete this; }
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDirect3DDevice9) { AddRef(); *ppv = this; return S_OK; }
        return m_real->QueryInterface(riid, ppv);
    }
    HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D9** pp) override { parent->AddRef(); *pp = parent; return S_OK; }
    int localFrame = 0;
    int traceUntil = -1;
    bool trace() const { return localFrame <= traceUntil; }
    void Desc(IDirect3DSurface9* s, char* out) {
        if (!s) { strcpy(out, "null"); return; }
        D3DSURFACE_DESC d; s->GetDesc(&d); sprintf(out, "%ux%u f%d", d.Width, d.Height, d.Format);
    }
    void TraceDraw(const char* what, int a, int b) {
        if (!trace()) return;
        IDirect3DSurface9* rt = nullptr; m_real->GetRenderTarget(0, &rt);
        char rs[64]; Desc(rt, rs); if (rt) rt->Release();
        IDirect3DBaseTexture9* t = nullptr; m_real->GetTexture(0, &t);
        char ts[64] = "null";
        if (t) {
            if (t->GetType() == D3DRTYPE_TEXTURE) { D3DSURFACE_DESC d; ((IDirect3DTexture9*)t)->GetLevelDesc(0, &d); sprintf(ts, "%ux%u f%d u%lx", d.Width, d.Height, d.Format, d.Usage); }
            t->Release();
        }
        IDirect3DVertexShader9* vs = nullptr; m_real->GetVertexShader(&vs); if (vs) vs->Release();
        IDirect3DPixelShader9* ps = nullptr; m_real->GetPixelShader(&ps); if (ps) ps->Release();
        DWORD fvf = 0; m_real->GetFVF(&fvf);
        D3DVIEWPORT9 vp; m_real->GetViewport(&vp);
        DWORD mn, mg; m_real->GetSamplerState(0, D3DSAMP_MINFILTER, &mn); m_real->GetSamplerState(0, D3DSAMP_MAGFILTER, &mg);
        DWORD z; m_real->GetRenderState(D3DRS_ZENABLE, &z);
        Log("  [f%d] z%lu %s %d,%d RT=%s tex0=%s vs=%p ps=%p fvf=0x%lx vp=%lu,%lu %lux%lu filt=%lu/%lu", localFrame, z, what, a, b, rs, ts, vs, ps, fvf, vp.X, vp.Y, vp.Width, vp.Height, mn, mg);
    }
    HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE t, UINT s, UINT c) override { TraceDraw("DrawPrimitive", t, c); return m_real->DrawPrimitive(t, s, c); }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE t, INT b, UINT mi, UINT nv, UINT si, UINT pc) override { TraceDraw("DrawIndexedPrimitive", t, pc); return m_real->DrawIndexedPrimitive(t, b, mi, nv, si, pc); }
    HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE t, UINT c, const void* d, UINT st) override {
        TraceDraw("DrawPrimitiveUP", t, c);
        if (trace()) { const float* f = (const float*)d; Log("     stride=%u v0=%g,%g,%g,%g,%g,%g v1=%g,%g v2=%g,%g", st, f[0], f[1], f[2], f[3], f[4], f[5], f[st/4], f[st/4+1], f[st/2], f[st/2+1]); }
        return m_real->DrawPrimitiveUP(t, c, d, st);
    }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE t, UINT mi, UINT nv, UINT pc, const void* id, D3DFORMAT f, const void* vd, UINT st) override { TraceDraw("DrawIndexedPrimitiveUP", t, pc); return m_real->DrawIndexedPrimitiveUP(t, mi, nv, pc, id, f, vd, st); }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantF(UINT r, const float* d, UINT c) override {
        if (trace() && r < 8) Log("     VSConstF r%u n%u: %g %g %g %g", r, c, d[0], d[1], d[2], d[3]);
        return m_real->SetVertexShaderConstantF(r, d, c);
    }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantF(UINT r, const float* d, UINT c) override {
        if (trace() && r < 8) Log("     PSConstF r%u n%u: %g %g %g %g", r, c, d[0], d[1], d[2], d[3]);
        return m_real->SetPixelShaderConstantF(r, d, c);
    }
    HRESULT STDMETHODCALLTYPE Present(const RECT* s, const RECT* d, HWND w, const RGNDATA* rg) override {
        g_frame++; localFrame++;
        if ((localFrame % 30) == 0 && GetFileAttributesA(g_trig) != INVALID_FILE_ATTRIBUTES) { DeleteFileA(g_trig); traceUntil = localFrame + 1; Log("==== TRACE start"); }
        if (trace()) Log("---- Present localFrame=%d", localFrame);
        if (g_presentLogs < 20 || (g_frame % 600) == 0) {
            g_presentLogs++;
            Log("Present #%d src=%s%ld,%ld,%ld,%ld dst=%s%ld,%ld,%ld,%ld hwnd=%p", g_frame,
                s ? "" : "NULL ", s ? s->left : 0, s ? s->top : 0, s ? s->right : 0, s ? s->bottom : 0,
                d ? "" : "NULL ", d ? d->left : 0, d ? d->top : 0, d ? d->right : 0, d ? d->bottom : 0, w);
        }
        return m_real->Present(s, d, w, rg);
    }
    HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* pp) override {
        LogPP("Reset", pp);
        HRESULT hr = m_real->Reset(pp);
        Log("  -> 0x%08lx", hr);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT sc, UINT i, D3DBACKBUFFER_TYPE t, IDirect3DSurface9** pp) override {
        Log("GetBackBuffer(%u,%u)", sc, i);
        return m_real->GetBackBuffer(sc, i, t, pp);
    }
    HRESULT STDMETHODCALLTYPE GetSwapChain(UINT i, IDirect3DSwapChain9** pp) override {
        Log("GetSwapChain(%u)", i);
        return m_real->GetSwapChain(i, pp);
    }
    HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS* pp, IDirect3DSwapChain9** sc) override {
        LogPP("CreateAdditionalSwapChain", pp);
        return m_real->CreateAdditionalSwapChain(pp, sc);
    }
    HRESULT STDMETHODCALLTYPE CreateTexture(UINT w, UINT h, UINT l, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DTexture9** t, HANDLE* sh) override {
        static int n;
        if (w <= 128 && h <= 128) {
            void** fp = (void**)__builtin_frame_address(0); char b[256]; int o = sprintf(b, "smalltex stack:");
            for (int i = 0; i < 10 && fp; i++) { o += sprintf(b + o, " %p", (void*)((char*)fp[1] - (char*)GetModuleHandleA(0) + 0x400000)); fp = (void**)fp[0]; if ((uintptr_t)fp < 0x10000) break; }
            static unsigned seen[256]; static int ns; unsigned hsh = 5381; for (char* c = b; *c; c++) hsh = hsh * 33 + *c;
            bool f = false; for (int i = 0; i < ns; i++) if (seen[i] == hsh) f = true;
            if (!f && ns < 256) { seen[ns++] = hsh; Log("%s (first %ux%u)", b, w, h); } }
        if (u & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL))
            Log("CreateTexture RT/DS %ux%u levels=%u usage=0x%lx fmt=%d pool=%d", w, h, l, u, f, p);
        else if (n++ < 60 || n % 200 == 0)
            Log("CreateTexture #%d %ux%u levels=%u usage=0x%lx fmt=%d pool=%d", n, w, h, l, u, f, p);
        HRESULT hr_ = m_real->CreateTexture(w, h, l, u, f, p, t, sh);
        if (SUCCEEDED(hr_)) HookTexVtbl(*t);
        return hr_;
    }
    HRESULT STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture9* a, IDirect3DBaseTexture9* b) override {
        static int n; if (n++ < 20) Log("UpdateTexture");
        return m_real->UpdateTexture(a, b);
    }
    HRESULT STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9* a, const RECT* r, IDirect3DSurface9* b, const POINT* pt) override {
        static int n; if (n++ < 20) { D3DSURFACE_DESC da, db; a->GetDesc(&da); b->GetDesc(&db); Log("UpdateSurface %ux%u -> %ux%u", da.Width, da.Height, db.Width, db.Height); }
        return m_real->UpdateSurface(a, r, b, pt);
    }
    HRESULT STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9* a, IDirect3DSurface9* b) override {
        D3DSURFACE_DESC da, db; a->GetDesc(&da); b->GetDesc(&db);
        Log("GetRenderTargetData %ux%u -> %ux%u frame=%d", da.Width, da.Height, db.Width, db.Height, g_frame);
        return m_real->GetRenderTargetData(a, b);
    }
    HRESULT STDMETHODCALLTYPE GetFrontBufferData(UINT sc, IDirect3DSurface9* s) override {
        Log("GetFrontBufferData");
        return m_real->GetFrontBufferData(sc, s);
    }
    HRESULT STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT9* v) override {
        static DWORD seen[64][4]; static int ns;
        bool found = false;
        for (int i = 0; i < ns; i++) if (seen[i][0] == v->X && seen[i][1] == v->Y && seen[i][2] == v->Width && seen[i][3] == v->Height) found = true;
        if (!found && ns < 64) { seen[ns][0] = v->X; seen[ns][1] = v->Y; seen[ns][2] = v->Width; seen[ns][3] = v->Height; ns++;
            Log("SetViewport new %lu,%lu %lux%lu frame=%d", v->X, v->Y, v->Width, v->Height, g_frame); }
        return m_real->SetViewport(v);
    }
    HRESULT STDMETHODCALLTYPE SetScissorRect(const RECT* r) override {
        static int n; if (n++ < 20) Log("SetScissorRect %ld,%ld,%ld,%ld", r->left, r->top, r->right, r->bottom);
        return m_real->SetScissorRect(r);
    }
    HRESULT STDMETHODCALLTYPE Clear(DWORD c, const D3DRECT* r, DWORD fl, D3DCOLOR col, float z, DWORD s) override {
        static int n; if (c && n++ < 20) Log("Clear with %lu rects first=%ld,%ld,%ld,%ld", c, r[0].x1, r[0].y1, r[0].x2, r[0].y2);
        return m_real->Clear(c, r, fl, col, z, s);
    }
    HRESULT STDMETHODCALLTYPE ColorFill(IDirect3DSurface9* s, const RECT* r, D3DCOLOR c) override {
        static int n; if (n++ < 20) Log("ColorFill");
        return m_real->ColorFill(s, r, c);
    }
    HRESULT STDMETHODCALLTYPE SetDepthStencilSurface(IDirect3DSurface9* s) override {
        static int n; if (n++ < 20 && s) { D3DSURFACE_DESC d; s->GetDesc(&d); Log("SetDepthStencilSurface %ux%u", d.Width, d.Height); }
        return m_real->SetDepthStencilSurface(s);
    }
    HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurface(UINT w, UINT h, D3DFORMAT f, D3DPOOL p, IDirect3DSurface9** s, HANDLE* sh) override {
        static int n; if (n++ < 20) Log("CreateOffscreenPlainSurface %ux%u fmt=%d pool=%d", w, h, f, p);
        return m_real->CreateOffscreenPlainSurface(w, h, f, p, s, sh);
    }
    HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, DWORD q, WINBOOL lk, IDirect3DSurface9** s, HANDLE* sh) override {
        Log("CreateRenderTarget %ux%u fmt=%d ms=%d", w, h, f, ms);
        return m_real->CreateRenderTarget(w, h, f, ms, q, lk, s, sh);
    }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, DWORD q, WINBOOL d, IDirect3DSurface9** s, HANDLE* sh) override {
        Log("CreateDepthStencilSurface %ux%u fmt=%d ms=%d", w, h, f, ms);
        return m_real->CreateDepthStencilSurface(w, h, f, ms, q, d, s, sh);
    }
    HRESULT STDMETHODCALLTYPE StretchRect(IDirect3DSurface9* a, const RECT* ra, IDirect3DSurface9* b, const RECT* rb, D3DTEXTUREFILTERTYPE f) override {
        static int n; if (n++ < 30) {
            D3DSURFACE_DESC da, db; a->GetDesc(&da); b->GetDesc(&db);
            Log("StretchRect %ux%u -> %ux%u filter=%d", da.Width, da.Height, db.Width, db.Height, f);
        }
        return m_real->StretchRect(a, ra, b, rb, f);
    }
    HRESULT STDMETHODCALLTYPE SetRenderTarget(DWORD i, IDirect3DSurface9* s) override {
        static int n; if (n++ < 40 && s) {
            D3DSURFACE_DESC d; s->GetDesc(&d);
            Log("SetRenderTarget(%lu) %ux%u fmt=%d frame=%d", i, d.Width, d.Height, d.Format, g_frame);
        }
        return m_real->SetRenderTarget(i, s);
    }
    HRESULT STDMETHODCALLTYPE GetRenderTarget(DWORD i, IDirect3DSurface9** s) override {
        static int n; if (n++ < 20) Log("GetRenderTarget(%lu)", i);
        return m_real->GetRenderTarget(i, s);
    }
    HRESULT STDMETHODCALLTYPE SetSamplerState(DWORD s, D3DSAMPLERSTATETYPE t, DWORD v) override {
        static int n; if (n++ < 60 && (t == D3DSAMP_MINFILTER || t == D3DSAMP_MAGFILTER || t == D3DSAMP_MIPFILTER || t == D3DSAMP_MAXANISOTROPY))
            Log("SetSamplerState s=%lu type=%d val=%lu frame=%d", s, t, v, g_frame);
        return m_real->SetSamplerState(s, t, v);
    }
    HRESULT STDMETHODCALLTYPE CreatePixelShader(const DWORD* f, IDirect3DPixelShader9** p) override {
        static int n; n++; if (n % 50 == 1) Log("CreatePixelShader count=%d", n);
        return m_real->CreatePixelShader(f, p);
    }
};

class ProbeD3D : public Direct3D9Base {
public:
    ULONG refs = 1;
    explicit ProbeD3D(IDirect3D9* r) : Direct3D9Base(r) {}
    ULONG STDMETHODCALLTYPE AddRef() override { ++refs; return m_real->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = m_real->Release();
        if (--refs == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE CreateDevice(UINT a, D3DDEVTYPE t, HWND fw, DWORD bf, D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out) override {
        Log("CreateDevice adapter=%u type=%d focus=%p behavior=0x%lx", a, t, fw, bf);
        LogPP("  pp", pp);
        if (fw) { RECT rc; GetClientRect(fw, &rc); Log("   focus client %ldx%ld", rc.right, rc.bottom); }
        D3DDISPLAYMODE dm; m_real->GetAdapterDisplayMode(a, &dm);
        Log("   desktop mode %ux%u @%u", dm.Width, dm.Height, dm.RefreshRate);
        IDirect3DDevice9* real = nullptr;
        HRESULT hr = m_real->CreateDevice(a, t, fw, bf, pp, &real);
        Log("  -> 0x%08lx", hr);
        if (FAILED(hr)) { *out = nullptr; return hr; }
        *out = new ProbeDevice(real, this);
        AddRef();
        return hr;
    }
};

static HMODULE RealD3D9() {
    static HMODULE h;
    if (!h) {
        char p[MAX_PATH]; GetSystemDirectoryA(p, MAX_PATH); strcat(p, "\\d3d9.dll");
        h = LoadLibraryA(p);
    }
    return h;
}

extern "C" IDirect3D9* WINAPI Direct3DCreate9(UINT sdk) {
    typedef IDirect3D9*(WINAPI * Fn)(UINT);
    Fn f = (Fn)GetProcAddress(RealD3D9(), "Direct3DCreate9");
    IDirect3D9* r = f ? f(sdk) : nullptr;
    Log("Direct3DCreate9(%u) -> %p", sdk, r);
    return r ? new ProbeD3D(r) : nullptr;
}
